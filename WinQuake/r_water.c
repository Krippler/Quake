/*
Copyright (C) 1996-1997 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// r_water.c -- see-through water, slime, lava and teleporters
//
// Drawing a liquid surface translucent is the easy half. It leaves the edge
// list the way a fence does (r_fence.c), so the room under it is drawn, and is
// put back over the finished frame, blended through a table (r_alpha.c) and
// tested against the z the world wrote.
//
// The hard half is not in the renderer at all. What is under the water has to
// have been drawn, and the renderer only draws what the map's vis data says
// can be seen from where you are. id's vis tool treated a liquid surface as a
// wall, so on a map compiled the ordinary way, standing on the shore, the lake
// bed is not in view: it is never drawn, and a see-through surface would show
// whatever the previous frame left there. Maps compiled for it ("vis -water",
// and the re-release's own) let the two sides see each other.
//
// So whether a kind of liquid can be seen through is a property of the map,
// read from its vis data when it loads: a leaf with a liquid surface in it
// that can see a leaf on the other side of that surface -- air from water,
// water from air -- says the compiler let vis through. That is the test
// QuakeSpasm and the other GL engines use, per kind of liquid, because a map
// can have been compiled with lava left opaque. A map with no vis data at all
// draws everything everywhere, so it passes.
//
// A brush model's liquid (a func_water, say) is not in the vis data either way
// -- what is behind a moving model is always drawn -- so it is always allowed.
//
// How see-through, per kind:
//   r_wateralpha                water, and the default for the others
//   r_slimealpha, r_lavaalpha,  0 to follow r_wateralpha, else their own
//   r_telealpha
//   worldspawn "wateralpha", "slimealpha", "lavaalpha", "telealpha" -- set by
//   the map's author, and they win over the cvars, as in the GL engines.
//
// Alpha is rounded to eighths, like every other blend here; 1 is opaque and
// costs nothing, since such a surface never leaves the edge list.
//

#include "quakedef.h"
#include "r_local.h"
#include "d_local.h"

enum {LIQ_WATER, LIQ_SLIME, LIQ_LAVA, LIQ_TELE, LIQ_KINDS};

static const char	*liq_name[LIQ_KINDS] = {"water", "slime", "lava", "teleporters"};

cvar_t	r_wateralpha = {"r_wateralpha", "0.6", true};
cvar_t	r_slimealpha = {"r_slimealpha", "0", true};
cvar_t	r_lavaalpha = {"r_lavaalpha", "0", true};
cvar_t	r_telealpha = {"r_telealpha", "0", true};

static cvar_t	*liq_cvar[LIQ_KINDS] = {&r_wateralpha, &r_slimealpha,
										&r_lavaalpha, &r_telealpha};

static float	liq_mapalpha[LIQ_KINDS];	// from worldspawn, or -1
static qboolean	liq_vised[LIQ_KINDS];		// the map lets vis through it
static qboolean	liq_present[LIQ_KINDS];		// the world has a surface of it

// worked out once a frame by R_WaterSetupFrame
static byte		*liq_worldblend[LIQ_KINDS];
static float	liq_alpha[LIQ_KINDS];


/*
================
R_LiquidKind
================
*/
static int R_LiquidKind (msurface_t *fa)
{
	const char	*name = fa->texinfo->texture->name + 1;	// past the '*'

	if (!Q_strncasecmp ((char *)name, "lava", 4))
		return LIQ_LAVA;
	if (!Q_strncasecmp ((char *)name, "slime", 5))
		return LIQ_SLIME;
	if (!Q_strncasecmp ((char *)name, "tele", 4))
		return LIQ_TELE;
	return LIQ_WATER;
}


/*
================
R_WaterInit
================
*/
void R_WaterInit (void)
{
	int		i;

	for (i=0 ; i<LIQ_KINDS ; i++)
		Cvar_RegisterVariable (liq_cvar[i]);
}


/*
================
R_WaterSetupFrame

The alpha each kind of liquid is drawn at this frame, and the blend table for
it on the world.
================
*/
void R_WaterSetupFrame (void)
{
	int		i;
	float	a;

	for (i=0 ; i<LIQ_KINDS ; i++)
	{
		if (liq_mapalpha[i] >= 0)
			a = liq_mapalpha[i];
		else if (i != LIQ_WATER && liq_cvar[i]->value > 0)
			a = liq_cvar[i]->value;
		else
			a = r_wateralpha.value;

		if (a < 0)
			a = 0;
		if (a > 1)
			a = 1;
		liq_alpha[i] = a;
		liq_worldblend[i] = liq_vised[i] ? R_BlendMapAlpha (a) : NULL;
	}
}


/*
================
R_WaterBlend

The table a liquid face is to be blended through this frame, or NULL to draw
it opaque in the edge list as id did. currententity and insubmodel say whose
face it is, as they do everywhere in R_RenderFace.
================
*/
byte *R_WaterBlend (msurface_t *fa)
{
	int		kind = R_LiquidKind (fa);
	float	a;

	if (!insubmodel)
		return liq_worldblend[kind];

	a = liq_alpha[kind];
	if (currententity->alpha != ENTALPHA_DEFAULT)
		a *= ENTALPHA_DECODE (currententity->alpha);
	return R_BlendMapAlpha (a);
}


/*
================
R_WaterNewMap

Reads the map's own alphas from worldspawn and works out, from the vis data,
which kinds of liquid it was compiled to be seen through.
================
*/
void R_WaterNewMap (void)
{
	model_t		*m = cl.worldmodel;
	mleaf_t		*leaf, *other;
	msurface_t	**mark;
	byte		*vis;
	int			i, j, k, kinds, rowbytes;
	char		key[128], value[128];
	const char	*data;
	float		want;

	for (i=0 ; i<LIQ_KINDS ; i++)
	{
		liq_mapalpha[i] = -1;
		liq_vised[i] = false;
		liq_present[i] = false;
	}

	if (!m)
		return;

//
// worldspawn's keys
//
	data = m->entities ? COM_Parse (m->entities) : NULL;
	if (data && com_token[0] == '{')
	{
		while (1)
		{
			data = COM_Parse ((char *)data);
			if (!data || com_token[0] == '}')
				break;
			Q_strncpy (key, com_token, sizeof(key) - 1);
			key[sizeof(key) - 1] = 0;
			data = COM_Parse ((char *)data);
			if (!data)
				break;
			Q_strncpy (value, com_token, sizeof(value) - 1);
			value[sizeof(value) - 1] = 0;

			for (i=0 ; i<LIQ_KINDS ; i++)
			{
				static const char	*keys[LIQ_KINDS] =
					{"wateralpha", "slimealpha", "lavaalpha", "telealpha"};

				if (!Q_strcasecmp (key, (char *)keys[i]))
					liq_mapalpha[i] = Q_atof (value);
			}
		}
	}

//
// the vis data: a leaf holding a liquid surface that can see a leaf of other
// contents, air or liquid, means vis was let through that kind of surface
//
	rowbytes = (m->numleafs + 7) >> 3;

	for (i=1 ; i<=m->numleafs ; i++)
	{
		leaf = &m->leafs[i];
		if (leaf->contents == CONTENTS_SOLID || leaf->contents == CONTENTS_SKY)
			continue;

		kinds = 0;
		mark = leaf->firstmarksurface;
		for (j=0 ; j<leaf->nummarksurfaces ; j++)
			if (mark[j]->flags & SURF_DRAWTURB)
				kinds |= 1 << R_LiquidKind (mark[j]);
		if (!kinds)
			continue;

		for (k=0 ; k<LIQ_KINDS ; k++)
			if (kinds & (1 << k))
				liq_present[k] = true;

		if ((kinds & ~(liq_vised[0] | liq_vised[1] << 1 | liq_vised[2] << 2
					   | liq_vised[3] << 3)) == 0)
			continue;			// nothing more this leaf could tell us

		vis = Mod_LeafPVS (leaf, m);
		for (j=0 ; j<rowbytes ; j++)
		{
			if (!vis[j])
				continue;
			for (k=0 ; k<8 && j*8 + k < m->numleafs ; k++)
			{
				if (!(vis[j] & (1 << k)))
					continue;
				other = &m->leafs[j*8 + k + 1];
				if (other->contents == leaf->contents
					|| other->contents == CONTENTS_SOLID
					|| other->contents == CONTENTS_SKY)
					continue;
				break;
			}
			if (k < 8 && j*8 + k < m->numleafs)
				break;
		}
		if (j == rowbytes)
			continue;

		for (k=0 ; k<LIQ_KINDS ; k++)
			if (kinds & (1 << k))
				liq_vised[k] = true;
	}

//
// Said once, when it matters: you asked for see-through water and this map
// cannot show it.
//
	for (i=0 ; i<LIQ_KINDS ; i++)
	{
		if (!liq_present[i] || liq_vised[i])
			continue;
		if (liq_mapalpha[i] >= 0)
			want = liq_mapalpha[i];
		else if (i != LIQ_WATER && liq_cvar[i]->value > 0)
			want = liq_cvar[i]->value;
		else
			want = r_wateralpha.value;
		if (want < 0.9375)
			Con_Printf ("This map was not compiled to see through its %s, "
						"so it is drawn solid.\n", liq_name[i]);
	}
}


/*
=============
D_DrawTurbulentBlendSpans

A liquid face drawn over the finished frame: the warp of Turbulent8, the z
test of D_SpriteDrawSpans, blended through d_blendmap. Spans are in the
sspan_t form the fence pass makes. Does not write z, so a translucent model
behind the water is still drawn, through it.
=============
*/
void D_DrawTurbulentBlendSpans (sspan_t *pspan)
{
	int				count, spancount, izi, izistep, sturb, tturb;
	int				*turb;
	byte			*pbase, *pdest, *fogrow, pix;
	short			*pz;
	fixed16_t		s, t, snext, tnext, sstep, tstep;
	float			sdivz, tdivz, zi, z, du, dv, spancountminus1;
	float			sdivz16stepu, tdivz16stepu, zi16stepu;

	turb = sintable + ((int)(cl.time*SPEED)&(CYCLE-1));
	pbase = (byte *)cacheblock;

	sstep = 0;
	tstep = 0;

	sdivz16stepu = d_sdivzstepu * 16;
	tdivz16stepu = d_tdivzstepu * 16;
	zi16stepu = d_zistepu * 16;
	izistep = (int)(d_zistepu * 0x8000 * 0x10000);

	do
	{
		count = pspan->count;
		if (count <= 0)
			goto NextSpan;

		pdest = (byte *)d_viewbuffer + (screenwidth * pspan->v) + pspan->u;
		pz = d_pzbuffer + (d_zwidth * pspan->v) + pspan->u;

		du = (float)pspan->u;
		dv = (float)pspan->v;

		sdivz = d_sdivzorigin + dv*d_sdivzstepv + du*d_sdivzstepu;
		tdivz = d_tdivzorigin + dv*d_tdivzstepv + du*d_tdivzstepu;
		zi = d_ziorigin + dv*d_zistepv + du*d_zistepu;
		z = (float)0x10000 / zi;
		izi = (int)(zi * 0x8000 * 0x10000);

		s = (int)(sdivz * z) + sadjust;
		if (s > bbextents)
			s = bbextents;
		else if (s < 0)
			s = 0;

		t = (int)(tdivz * z) + tadjust;
		if (t > bbextentt)
			t = bbextentt;
		else if (t < 0)
			t = 0;

		do
		{
			spancount = count >= 16 ? 16 : count;
			count -= spancount;

			if (count)
			{
				sdivz += sdivz16stepu;
				tdivz += tdivz16stepu;
				zi += zi16stepu;
				z = (float)0x10000 / zi;

				snext = (int)(sdivz * z) + sadjust;
				if (snext > bbextents)
					snext = bbextents;
				else if (snext < 16)
					snext = 16;

				tnext = (int)(tdivz * z) + tadjust;
				if (tnext > bbextentt)
					tnext = bbextentt;
				else if (tnext < 16)
					tnext = 16;

				sstep = (snext - s) >> 4;
				tstep = (tnext - t) >> 4;
			}
			else
			{
				spancountminus1 = (float)(spancount - 1);
				sdivz += d_sdivzstepu * spancountminus1;
				tdivz += d_tdivzstepu * spancountminus1;
				zi += d_zistepu * spancountminus1;
				z = (float)0x10000 / zi;

				snext = (int)(sdivz * z) + sadjust;
				if (snext > bbextents)
					snext = bbextents;
				else if (snext < 16)
					snext = 16;

				tnext = (int)(tdivz * z) + tadjust;
				if (tnext > bbextentt)
					tnext = bbextentt;
				else if (tnext < 16)
					tnext = 16;

				if (spancount > 1)
				{
					sstep = (snext - s) / (spancount - 1);
					tstep = (tnext - t) / (spancount - 1);
				}
			}

			s &= (CYCLE<<16)-1;
			t &= (CYCLE<<16)-1;

		// fog for the run, from the z at its far end, as Turbulent8 does
			fogrow = r_fogenabled ? r_fogmap[R_FOGLEVEL(z * (1.0/0x10000))]
								  : NULL;

			do
			{
				if (*pz <= (izi >> 16))
				{
					sturb = ((s + turb[(t>>16)&(CYCLE-1)])>>16)&63;
					tturb = ((t + turb[(s>>16)&(CYCLE-1)])>>16)&63;
					pix = pbase[(tturb<<6) + sturb];
					if (fogrow)
						pix = fogrow[pix];
					*pdest = d_blendmap[(pix<<8) | *pdest];
				}
				izi += izistep;
				pdest++;
				pz++;
				s += sstep;
				t += tstep;
			} while (--spancount > 0);

			s = snext;
			t = tnext;

		} while (count > 0);

NextSpan:
		pspan++;

	} while (pspan->count != DS_SPAN_LIST_END);
}
