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
// r_skybox.c -- skyboxes for the software renderer

//
// A map can name a skybox, six pictures of a sky taken looking along each
// axis, in a "sky" key on its worldspawn (also spelled "skyname" or "skybox"):
// gfx/env/NAMErt, bk, lf, ft, up and dn, in TGA or PCX. The re-release's maps
// and most modern ones do. GL engines draw the sky from them; id's software
// renderer only had the scrolling two-layer sky, so this draws the box instead
// wherever a sky surface is on screen: each pixel looks up the face its view
// direction points at.
//
// The faces are named and laid out as FitzQuake and QuakeSpasm have them, so a
// box made for those looks the same here. They are matched to the palette
// when loaded, since everything here is drawn in 256 colours.
//

#include "quakedef.h"
#include "r_local.h"
#include "d_local.h"

typedef struct
{
	byte	*pixels;		// palette indices, top row first
	int		width, height;
} skyface_t;

// by axis: +x, -x, +y, -y, +z, -z
static skyface_t	skyfaces[6];
static char			skyname[64];
qboolean			r_skybox;		// a box is loaded and drawn

// file suffix for each axis, and how a direction becomes s and t on it:
// QuakeSpasm's vec_to_st, with its face order
static const char	*skysuffix[6] = {"rt", "lf", "bk", "ft", "up", "dn"};
static const int	vec_to_st[6][3] =
{
	{-2, 3, 1},
	{ 2, 3,-1},
	{-3, 1, 2},
	{ 3, 1,-2},
	{-2,-1, 3},
	{-2, 1,-3}
};

/*
=============================================================================

LOADING

=============================================================================
*/

// the nearest palette colour to each 15-bit colour, built the first time a
// box is loaded; index 255 is left out, as it is see-through in places
static byte		*rgbtopal;

static void R_BuildRGBToPal (void)
{
	int		r, g, b, i, best, bestd, d, dr, dg, db;
	byte	*pal = host_basepal;

	if (rgbtopal)
		return;
	rgbtopal = malloc (32768);
	if (!rgbtopal)
		Sys_Error ("R_BuildRGBToPal: out of memory");
	for (r=0 ; r<32 ; r++)
		for (g=0 ; g<32 ; g++)
			for (b=0 ; b<32 ; b++)
			{
				best = 0;
				bestd = 0x7fffffff;
				for (i=0 ; i<255 ; i++)
				{
					dr = pal[i*3] - (r<<3 | r>>2);
					dg = pal[i*3+1] - (g<<3 | g>>2);
					db = pal[i*3+2] - (b<<3 | b>>2);
					d = dr*dr*3 + dg*dg*4 + db*db*2;
					if (d < bestd)
					{
						bestd = d;
						best = i;
					}
				}
				rgbtopal[r<<10 | g<<5 | b] = best;
			}
}

static byte R_RGBToPal (int r, int g, int b)
{
	return rgbtopal[(r>>3)<<10 | (g>>3)<<5 | (b>>3)];
}

//
// A TGA: uncompressed or run-length, colour (24 or 32 bits) or grey (8),
// stored either way up. Into palette indices, top row first. NULL for any
// other kind, or one cut short.
//
static byte *R_LoadTGA (byte *f, int len, int *w, int *h)
{
	int		idlen, cmaptype, type, width, height, bpp, desc, cmaplen;
	int		cmapbits, x, y, n, count, bytes, row, total;
	byte	*p, *end, *out, pix[4];
	qboolean	rle, grey, packet;

	if (len < 18)
		return NULL;
	idlen = f[0];
	cmaptype = f[1];
	type = f[2];
	cmaplen = f[5] | f[6]<<8;
	cmapbits = f[7];
	width = f[12] | f[13]<<8;
	height = f[14] | f[15]<<8;
	bpp = f[16];
	desc = f[17];

	rle = type == 10 || type == 11;
	grey = type == 3 || type == 11;
	if ((type != 2 && type != 3 && type != 10 && type != 11)
		|| (grey ? bpp != 8 : bpp != 24 && bpp != 32)
		|| width <= 0 || height <= 0 || width > 4096 || height > 4096)
		return NULL;

	p = f + 18 + idlen + (cmaptype ? cmaplen * ((cmapbits + 7) / 8) : 0);
	end = f + len;
	bytes = bpp / 8;
	total = width * height;
	out = malloc (total);
	if (!out)
		return NULL;

	n = 0;
	count = 0;
	packet = false;
	while (n < total)
	{
		if (rle && !count)
		{
			if (p >= end)
				break;
			packet = (*p & 0x80) != 0;
			count = (*p++ & 0x7f) + 1;
			if (packet)
			{
				if (p + bytes > end)
					break;
				memcpy (pix, p, bytes);
				p += bytes;
			}
		}
		if (!rle || !packet)
		{
			if (p + bytes > end)
				break;
			memcpy (pix, p, bytes);
			p += bytes;
		}
		if (rle)
			count--;

	// TGA keeps rows bottom first unless bit 5 of the descriptor says not
		x = n % width;
		y = n / width;
		row = (desc & 0x20) ? y : height - 1 - y;
		out[row * width + x] = grey ? R_RGBToPal (pix[0], pix[0], pix[0])
			: R_RGBToPal (pix[2], pix[1], pix[0]);
		n++;
	}
	if (n < total)
	{
		free (out);
		return NULL;
	}
	*w = width;
	*h = height;
	return out;
}

//
// A PCX: 8 bits, run-length, its palette at the end. Its colours are matched
// to the game's like a TGA's, since a box's palette need not be id's.
//
static byte *R_LoadPCX (byte *f, int len, int *w, int *h)
{
	int		width, height, x, y, run, bpl;
	byte	*p, *end, *out, *pal, c;

	if (len < 128 + 769 || f[0] != 0x0a || f[2] != 1 || f[3] != 8
		|| f[len - 769] != 0x0c)
		return NULL;
	width = (f[8] | f[9]<<8) - (f[4] | f[5]<<8) + 1;
	height = (f[10] | f[11]<<8) - (f[6] | f[7]<<8) + 1;
	bpl = f[66] | f[67]<<8;
	if (width <= 0 || height <= 0 || width > 4096 || height > 4096
		|| bpl < width)
		return NULL;

	pal = f + len - 768;
	out = malloc (width * height);
	if (!out)
		return NULL;
	p = f + 128;
	end = f + len - 769;
	for (y=0 ; y<height ; y++)
		for (x=0 ; x<bpl ; )
		{
			if (p >= end)
			{
				free (out);
				return NULL;
			}
			c = *p++;
			run = 1;
			if ((c & 0xc0) == 0xc0)
			{
				run = c & 0x3f;
				if (p >= end)
				{
					free (out);
					return NULL;
				}
				c = *p++;
			}
			for ( ; run > 0 && x < bpl ; run--, x++)
				if (x < width)
					out[y*width + x] = R_RGBToPal (pal[c*3], pal[c*3+1],
												   pal[c*3+2]);
		}
	*w = width;
	*h = height;
	return out;
}

static void R_FreeSkybox (void)
{
	int		i;

	for (i=0 ; i<6 ; i++)
	{
		free (skyfaces[i].pixels);
		skyfaces[i].pixels = NULL;
	}
	r_skybox = false;
	skyname[0] = 0;
}

//
// Load the box NAME, or drop it for "". Faces missing or unreadable leave the
// map's own sky, and say which.
//
void R_LoadSkybox (const char *name)
{
	int		i, len, mark;
	char	path[MAX_QPATH];
	byte	*f;
	static const char	*ext[2] = {"tga", "pcx"};
	int		e;

	if (!Q_strcmp ((char *)name, skyname) && (r_skybox || !name[0]))
		return;
	R_FreeSkybox ();
	if (!name[0])
		return;
	if (strlen (name) >= sizeof(skyname) - 1)
	{
		Con_Printf ("Skybox name \"%s\" is too long\n", name);
		return;
	}

	R_BuildRGBToPal ();
	for (i=0 ; i<6 ; i++)
	{
		for (e=0 ; e<2 ; e++)
		{
			snprintf (path, sizeof(path), "gfx/env/%s%s.%s", name,
					  skysuffix[i], ext[e]);
			mark = Hunk_LowMark ();
			f = COM_LoadHunkFile (path);
			if (!f)
				continue;
			len = com_filesize;
			skyfaces[i].pixels = e ? R_LoadPCX (f, len, &skyfaces[i].width,
												&skyfaces[i].height)
				: R_LoadTGA (f, len, &skyfaces[i].width, &skyfaces[i].height);
			Hunk_FreeToLowMark (mark);
			if (skyfaces[i].pixels)
				break;
			Con_Printf ("Skybox %s: gfx/env/%s%s.%s is a kind of %s this "
						"can't read\n", name, name, skysuffix[i], ext[e],
						e ? "PCX" : "TGA");
		}
		if (!skyfaces[i].pixels)
		{
			Con_Printf ("Skybox %s has no gfx/env/%s%s.tga or .pcx; the "
						"map's own sky is drawn\n", name, name, skysuffix[i]);
			R_FreeSkybox ();
			return;
		}
	}

	strcpy (skyname, name);
	r_skybox = true;
}

//
// At each map: the box its worldspawn names, if any.
//
void R_SkyboxNewMap (void)
{
	char		key[128], value[128];
	const char	*data;

	R_FreeSkybox ();
	if (!cl.worldmodel || !cl.worldmodel->entities)
		return;

	data = COM_Parse (cl.worldmodel->entities);
	if (!data || com_token[0] != '{')
		return;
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
		if (!Q_strcasecmp (key, "sky") || !Q_strcasecmp (key, "skyname")
			|| !Q_strcasecmp (key, "skybox"))
		{
			R_LoadSkybox (value);
			return;
		}
	}
}

// "sky NAME" loads a box, "sky" says which is loaded, "sky none" drops it
void R_Sky_f (void)
{
	if (Cmd_Argc () < 2)
	{
		if (r_skybox)
			Con_Printf ("Skybox: %s\n", skyname);
		else
			Con_Printf ("No skybox; usage: sky <name>, from gfx/env\n");
		return;
	}
	R_LoadSkybox (Q_strcasecmp (Cmd_Argv (1), "none") ? Cmd_Argv (1) : "");
	if (r_skybox)
		Con_Printf ("Skybox: %s\n", skyname);
}

/*
=============================================================================

DRAWING

=============================================================================
*/

//
// The direction a pixel looks along is linear across a scan line, so it is
// stepped; each pixel then finds the face it points at and where on it.
//
void D_DrawSkyboxScans8 (espan_t *pspan)
{
	int			count, axis, j, x, y;
	byte		*pdest;
	float		v[3], dir[3], step[3], av[3], dv, s, t, fu, fv;
	skyface_t	*face;

	do
	{
		pdest = (byte *)d_viewbuffer + screenwidth * pspan->v + pspan->u;
		count = pspan->count;

		fu = (pspan->u - xcenter) / xscale;
		fv = (ycenter - pspan->v) / yscale;
		for (j=0 ; j<3 ; j++)
		{
			dir[j] = vpn[j] + fu*vright[j] + fv*vup[j];
			step[j] = vright[j] / xscale;
		}

		while (count-- > 0)
		{
			VectorCopy (dir, v);
			av[0] = fabs (v[0]);
			av[1] = fabs (v[1]);
			av[2] = fabs (v[2]);
			if (av[0] > av[1] && av[0] > av[2])
				axis = v[0] < 0 ? 1 : 0;
			else if (av[1] > av[2] && av[1] > av[0])
				axis = v[1] < 0 ? 3 : 2;
			else
				axis = v[2] < 0 ? 5 : 4;

			j = vec_to_st[axis][2];
			dv = j > 0 ? v[j-1] : -v[-j-1];
			if (dv < 0.0001)
				dv = 0.0001;
			dv = 1.0 / dv;
			j = vec_to_st[axis][0];
			s = (j < 0 ? -v[-j-1] : v[j-1]) * dv;
			j = vec_to_st[axis][1];
			t = (j < 0 ? -v[-j-1] : v[j-1]) * dv;

			face = &skyfaces[axis];
			x = (int)((s + 1) * 0.5 * face->width);
			y = (int)((1 - (t + 1) * 0.5) * face->height);
			if (x < 0)
				x = 0;
			else if (x >= face->width)
				x = face->width - 1;
			if (y < 0)
				y = 0;
			else if (y >= face->height)
				y = face->height - 1;
			*pdest++ = face->pixels[y * face->width + x];

			dir[0] += step[0];
			dir[1] += step[1];
			dir[2] += step[2];
		}
	} while ((pspan = pspan->pnext) != NULL);
}
