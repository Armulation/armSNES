#version 450
// Fast mode's line renderer (fastppu_render.c's Line, from Mednafen's snes_faust) on the GPU. Each canvas
// pixel is worked out from its line's registers and sprites (as the S-PPU fetched them), VRAM and CGRAM, to
// the value the CPU renderer puts in the canvas: the color in bits 0-14 and the brightness above it.
// gpuppu.c packs the lines (gpuppu.h's LINE_ words). Modes 0-5 and 7 are drawn, and mode 6 is drawn as 2,
// the way fastppu_render.c does it. Rows the CPU drew, for lines Fast mode doesn't take, are passed through
// from cpuRows. There's a fragment for each of the console's 256 columns, and it gives the canvas's two
// pixels there (hi-res's sub and main).

// The BG mode of the rows drawn (gpuppu.c draws runs of one mode), or 8 to use each row's own mode.
layout(constant_id = 0) const uint MODE = 8u;
// Which of gpuppu.c's passes this is: a BG layer's pixels (layer LAYER) into layerTex, the sprites' pixels
// into layerTex's fifth 256 columns, or the screens mixed from them into the canvas.
layout(constant_id = 1) const uint STAGE = 2u;
layout(constant_id = 2) const uint LAYER = 0u;
const uint STAGE_LAYER = 0u, STAGE_OBJ = 1u, STAGE_MIX = 2u;

layout(set = 0, binding = 0) uniform usampler2D lines;    // R32UI, one line's words per row
layout(set = 0, binding = 1) uniform usampler2D sprites;  // R32UI, two words per sprite, a line's per row
layout(set = 0, binding = 2) uniform usampler2D vram;     // R16UI, 256 words a row, 128 rows a version
layout(set = 0, binding = 3) uniform usampler2D cgram;    // R16UI, 256 colors a row, a row a version
layout(set = 0, binding = 4) uniform usampler2D cpuRows;  // RG32UI, 256 canvas pixel pairs a row
layout(set = 0, binding = 5) uniform usampler2D layerTex; // RG32UI, BG layers 0-3's 256 columns each, then the sprites'
layout(location = 0) out uvec2 canvas;
// The line words of the quad's two rows, the even row's and then the odd row's. rows.vert reads them once
// for all the fragments.
layout(location = 0) flat in uvec4 w0;
layout(location = 1) flat in uvec4 w1;
layout(location = 2) flat in uvec4 w2;
layout(location = 3) flat in uvec4 w3;
layout(location = 4) flat in uvec4 w4;
layout(location = 5) flat in uvec4 v0;
layout(location = 6) flat in uvec4 v1;
layout(location = 7) flat in uvec4 v2;
layout(location = 8) flat in uvec4 v3;
layout(location = 9) flat in uvec4 v4;

int row;
uint W[20];
uint vramRow;
int cgramRow;

// Reads a VRAM word. A tile's last planes past the end wrap round to the start, as on the console.
uint vramAt(uint a) {
	a &= 0x7FFFu;
	return texelFetch(vram, ivec2(int(a & 255u), int(vramRow + (a >> 8))), 0).r;
}

uint cg(uint i) {
	return texelFetch(cgram, ivec2(int(i & 255u), cgramRow), 0).r;
}

int sext16(uint v) {
	return int(v << 16) >> 16;
}

uint bgMode() { return W[0] & 0xFFu; }
// The mode's number, 0-7.
uint modeNumber() { return MODE < 8u ? MODE : W[0] & 7u; }
uint mosaic() { return (W[0] >> 8) & 0xFFu; }
uint mosaicYOffset() { return (W[0] >> 16) & 0xFFu; }
uint screenMode() { return W[0] >> 24; }
uint bgsc(uint n) { return (W[1] >> (8u * n)) & 0xFFu; }
uint bgnba(uint k) { return (W[2] >> (8u * k)) & 0xFFu; }
uint m7sel() { return (W[2] >> 16) & 0xFFu; }
uint cgwsel() { return W[2] >> 24; }
uint bghofs(uint n) { return (W[3u + (n >> 1)] >> (16u * (n & 1u))) & 0xFFFFu; }
uint bgvofs(uint n) { return (W[5u + (n >> 1)] >> (16u * (n & 1u))) & 0xFFFFu; }
int m7Matrix(uint k) { return sext16(W[7u + (k >> 1)] >> (16u * (k & 1u))); }
int m7Center(uint k) { return sext16(W[9] >> (16u * k)); }
int m7hofs() { return sext16(W[10]); }
int m7vofs() { return sext16(W[10] >> 16); }
uint wmSettings(uint k) { return (W[11] >> (8u * k)) & 0xFFu; }
uint cgadsub() { return W[11] >> 24; }
uint windowPos(uint w, uint e) { return (W[12] >> (16u * w + 8u * e)) & 0xFFu; }
uint wmLogic() { return W[13] & 0xFFFFu; }
uint fixedColor() { return W[13] >> 16; }
uint msEnable() { return W[14] & 0xFFu; }
uint ssEnable() { return (W[14] >> 8) & 0xFFu; }
uint wmMainEnable() { return (W[14] >> 16) & 0xFFu; }
uint wmSubEnable() { return W[14] >> 24; }
uint lineY() { return W[15] & 0xFFFFu; }
uint field() { return (W[15] >> 16) & 1u; }
uint brightness() { return W[16]; }
uint spriteCount() { return W[17]; }

uint dirColor(uint pix, uint palbase) {
	return ((pix & 0x07u) << 2) | ((pix & 0x38u) << 4) | ((pix & 0xC0u) << 7) | ((palbase & 0x4u) << 10) | ((palbase & 0x2u) << 5) |
	       ((palbase & 0x1u) << 1);
}

// The offset of a tilemap entry, where hx and vy are the pixel in the map. It's worked out the way DrawBG
// keeps tmoffs.
uint tmOffset(uint hx, uint vy, uint wmask, uint hshift) {
	return ((hx >> 3) & 0x1Fu) + ((hx << 2) & wmask) + (((vy << 2) & 0x3E0u) | ((vy & 0x100u) << hshift));
}

uint tmHShift(uint sc) {
	return (sc & 0x2u) != 0u ? ((sc & 0x1u) != 0u ? 3u : 2u) : 24u;
}

// GetOPTStrip's entry j. In mode 2 it holds BG3's tilemap entries in its row and the next row. In mode 4
// it's a single entry, with bit 15 saying which offset it is.
uint optStrip(uint j, bool size16, bool mode4) {
	uint sc = bgsc(2u);
	uint wmask = (sc & 0x1u) << 10, hshift = tmHShift(sc), tmbase = (sc & 0xFCu) << 8;
	uint hx = bghofs(2u) + 8u * j, vy = bgvofs(2u), vyNext = bgvofs(2u) + 8u;
	if (size16) {
		hx >>= 1, vy >>= 1, vyNext >>= 1;
	}
	uint tmp = vramAt((tmbase + tmOffset(hx, vy, wmask, hshift)) & 0x7FFFu);
	if (mode4) {
		tmp <<= (tmp & 0x8000u) >> 11;
	} else {
		tmp |= vramAt((tmbase + tmOffset(hx, vyNext, wmask, hshift)) & 0x7FFFu) << 16;
	}
	return tmp;
}

// DrawBG's pixel at sx, the column in its line buffer (0-255, or 0-511 in hires). Where the pixel isn't 0
// it's the color above the priority bits, which are prioOr's low half, or its high half for a high-priority
// tile.
uint bgPixel(uint n, uint sx, uint bpp, bool palbaseN, bool opt, bool hires, bool size16, bool dircolor, uint prioOr) {
	bool mosaicOn = ((mosaic() >> n) & 1u) != 0u;
	uint VOFS = lineY() - (mosaicOn ? mosaicYOffset() : 0u);
	uint HOFS = bghofs(n);
	if (hires && (screenMode() & 0x01u) != 0u) {
		VOFS <<= 1;
		if (!mosaicOn) {
			VOFS += field();
		}
	}
	VOFS += bgvofs(n);
	if (hires) {
		HOFS <<= 1;
	}
	uint fine = HOFS & 7u, slot = (sx + fine) >> 3, px = (sx + fine) & 7u;
	uint X = HOFS + 8u * slot;
	if (opt && slot > 0u) {
		uint hvo = optStrip(slot - 1u, (bgMode() & (0x10u << 2)) != 0u, modeNumber() == 4u);
		uint H = (hvo & (0x2000u << n)) != 0u ? (hvo & 0xFFFFu) : bghofs(n);
		if (hires) {
			H <<= 1;
		}
		X = H + (slot << 3);
		uint V = (hvo & (0x20000000u << n)) != 0u ? ((hvo >> 16) & 0xFFFFu) : bgvofs(n);
		VOFS = V + (lineY() - (mosaicOn ? mosaicYOffset() : 0u));
	}
	uint tileY = VOFS & 7u, hx = X, vy = VOFS, tno = 0u;
	if (hires || size16) {
		tno |= (hx & 8u) >> 3;
		hx >>= 1;
	}
	if (size16) {
		tno |= (vy & 8u) << 1;
		vy >>= 1;
	}
	uint sc = bgsc(n);
	uint nte = vramAt((((sc & 0xFCu) << 8) + tmOffset(hx, vy, (sc & 0x1u) << 10, tmHShift(sc))) & 0x7FFFu);
	uint vflip = (nte & 0x8000u) != 0u ? 7u : 0u;
	uint hflip = (nte >> 14) & 1u;
	uint effPrio = ((nte & 0x2000u) != 0u ? (prioOr >> 16) : prioOr) & 0xFFFFu;
	uint palBase = (nte & 0x1C00u) >> 10;
	uint tnoFlipped = 0u;
	if (size16 || hires) {
		tnoFlipped = tno ^ hflip;
	}
	if (size16) {
		tnoFlipped ^= (vflip << 2) & 0x10u;
	}
	uint tileNum = (nte + tnoFlipped) & 0x3FFu;
	uint chrbase = ((bgnba(n >> 1) >> ((n & 1u) * 4u)) & 0xFu) << 12;
	uint at = (chrbase + (tileY ^ vflip) + tileNum * (bpp / 2u) * 8u) & 0x7FFFu;
	uint bit = hflip != 0u ? px : 7u - px;
	uint planes = vramAt(at);
	uint pix = ((planes >> bit) & 1u) | (((planes >> (bit + 8u)) & 1u) << 1);
	if (bpp >= 4u) {
		planes = vramAt(at + 8u);
		pix |= (((planes >> bit) & 1u) << 2) | (((planes >> (bit + 8u)) & 1u) << 3);
	}
	if (bpp == 8u) {
		planes = vramAt(at + 16u);
		pix |= (((planes >> bit) & 1u) << 4) | (((planes >> (bit + 8u)) & 1u) << 5);
		planes = vramAt(at + 24u);
		pix |= (((planes >> bit) & 1u) << 6) | (((planes >> (bit + 8u)) & 1u) << 7);
	}
	uint color;
	if (bpp == 8u) {
		color = dircolor ? dirColor(pix, palBase) : cg(pix);
	} else {
		color = cg((palBase << bpp) + (palbaseN ? (n << 5) : 0u) + pix);
	}
	return (color << 16) | (pix != 0u ? effPrio : 0u);
}

// Whether a column is inside the windows (DoWindowBody's w), going by the layer's settings and logic.
// Layer 5 is the color window.
bool windowIn(uint layer, uint col) {
	uint settings = (wmSettings(layer >> 1) >> ((layer & 1u) << 2)) & 0xFu;
	uint logic = (wmLogic() >> (layer * 2u)) & 0x3u;
	bool w0 = (settings & 0x2u) != 0u, w1 = (settings & 0x8u) != 0u;
	bool in0 = (col >= windowPos(0u, 0u) && col <= windowPos(0u, 1u)) != ((settings & 0x1u) != 0u);
	bool in1 = (col >= windowPos(1u, 0u) && col <= windowPos(1u, 1u)) != ((settings & 0x4u) != 0u);
	if (w0 && w1) {
		return logic == 0u ? (in0 || in1) : logic == 1u ? (in0 && in1) : logic == 2u ? (in0 != in1) : (in0 == in1);
	}
	return w0 ? in0 : w1 ? in1 : false;
}

// The mask a layer's window leaves on its pixel at a column. Layers 0-3 are the BGs and 4 the sprites.
uint layerMask(uint layer, uint col) {
	uint settings = (wmSettings(layer >> 1) >> ((layer & 1u) << 2)) & 0xFu;
	if ((settings & 0xAu) == 0u || (((wmMainEnable() | wmSubEnable()) >> layer) & 1u) == 0u) {
		return 0xFFFFFFFFu;
	}
	uint inside = 0xFFFFFFFFu;
	if (((wmMainEnable() >> layer) & 1u) != 0u) {
		inside &= ~0x00FFu;
	}
	if (((wmSubEnable() >> layer) & 1u) != 0u) {
		inside &= ~0xFF00u;
	}
	return windowIn(layer, col) ? inside : 0xFFFFFFFFu;
}

// The color window's mask for the main screen at a column, which can prevent color math or clip to black.
uint colorWindowMask(uint col) {
	uint outside = 0xFFFFFFFFu, inside = 0xFFFFFFFFu;
	uint prevent = (cgwsel() >> 4) & 0x3u, clip = (cgwsel() >> 6) & 0x3u;
	if (prevent == 1u || prevent == 3u) {
		outside &= ~1u;
	}
	if (prevent == 2u || prevent == 3u) {
		inside &= ~1u;
	}
	if (clip == 1u || clip == 3u) {
		outside &= 9u;
	}
	if (clip == 2u || clip == 3u) {
		inside &= 9u;
	}
	return windowIn(5u, col) ? inside : outside;
}

// The sprites' windowed pixel at a column. It comes from the last of the line's tiles that isn't clear
// there, as in DrawSprites.
uint objPixel(uint col) {
	uint mask = 0xFFFFu;
	if ((cgadsub() & 0x10u) == 0u) {
		mask &= ~0x0001u;
	}
	if ((ssEnable() & 0x10u) == 0u) {
		mask &= ~0xF000u;
	}
	if ((msEnable() & 0x10u) == 0u) {
		mask &= ~0x00F0u;
	}
	uint v = 0u;
	uint count = spriteCount();
	for (uint s = 0u; s < count; ++s) {
		uint a = texelFetch(sprites, ivec2(int(2u * s), row), 0).r;
		int x = sext16(a);
		int px = int(col) - x;
		if (x <= -8 || x >= 256 || px < 0 || px >= 8) {
			continue;
		}
		uint d = texelFetch(sprites, ivec2(int(2u * s + 1u), row), 0).r;
		uint priority = (a >> 16) & 0x3u, hflip = (a >> 18) & 1u, palette = (a >> 24) & 0xFFu;
		uint shift = hflip != 0u ? uint(px) : 7u - uint(px);
		uint color = ((d >> shift) & 1u) | ((d >> (shift + 7u)) & 2u) | ((d >> (shift + 14u)) & 4u) | ((d >> (shift + 21u)) & 8u);
		if (color != 0u) {
			v = (cg((palette + color) & 0xFFu) << 16) | ((((priority + 1u) * 0x3030u) | ((palette & 0x40u) >> 6) | 2u) & mask);
		}
	}
	return v & layerMask(4u, col);
}

// GetBGPrioWCMBits for BG i.
uint prioBits(uint bgprio, uint i) {
	bgprio |= (((cgadsub() >> i) & 1u) * 0x00010001u) | 0x00020002u;
	if (((ssEnable() >> i) & 1u) != 0u) {
		bgprio |= (bgprio & 0x00F000F0u) << 8;
	}
	if (((msEnable() >> i) & 1u) == 0u) {
		bgprio &= ~0x00F000F0u;
	}
	return bgprio;
}

// A BG's pixel at a console column, with mosaic and the window applied (DoBGLayer, not hires).
uint bgLayer(uint n, uint col, uint bpp, bool palbaseN, bool opt, uint prioOr) {
	uint src = col;
	uint size = (mosaic() >> 4) + 1u;
	if (((mosaic() >> n) & 1u) != 0u && (mosaic() & 0xF0u) != 0u) {
		src = col - col % size;
	}
	bool dircolor = bpp == 8u && (cgwsel() & 0x01u) != 0u;
	return bgPixel(n, src, bpp, palbaseN, opt, false, (bgMode() & (0x10u << n)) != 0u, dircolor, prioOr) & layerMask(n, col);
}

// The same for hires (modes 5 and 6), giving the pixel at one of the 512 columns.
uint bgHires(uint n, uint h, uint bpp, uint prioOr) {
	uint src = h;
	if (((mosaic() >> n) & 1u) != 0u) {
		uint c = h >> 1, size = (mosaic() >> 4) + 1u;
		src = 2u * (c - c % size);
	}
	return bgPixel(n, src, bpp, false, false, true, (bgMode() & (0x10u << n)) != 0u, false, prioOr) & layerMask(n, h >> 1);
}

int funny(int val) {
	int v = sext16(uint(val) & 0xFFFFu);
	int ret = v & 0x3FF;
	if ((v & 0x2000) != 0) {
		ret |= ~0x3FF;
	}
	return ret;
}

int m7Mul(int m, int v) {
	return (m * v) & ~0x3F;
}

// Mode 7's 8-bit color number at a console column (DrawMODE7).
uint m7Pixel(uint col) {
	uint sel = m7sel();
	bool hflip = (sel & 0x01u) != 0u, vflip = (sel & 0x02u) != 0u, size = (sel & 0x80u) != 0u, fill = (sel & 0x40u) != 0u;
	uint ly = lineY() - ((mosaic() & 0x1u) != 0u ? mosaicYOffset() : 0u);
	if (vflip) {
		ly ^= 0xFFu;
	}
	int lineAt = sext16(ly & 0xFFFFu);
	int hoca = funny(m7hofs() - m7Center(0u)), voca = funny(m7vofs() - m7Center(1u));
	int m0 = m7Matrix(0u), m1 = m7Matrix(1u), m2 = m7Matrix(2u), m3 = m7Matrix(3u);
	uint x = uint(m7Mul(m0, hoca) + m7Mul(m1, lineAt) + m7Mul(m1, voca) + (m7Center(0u) << 8));
	uint y = uint(m7Mul(m2, hoca) + m7Mul(m3, lineAt) + m7Mul(m3, voca) + (m7Center(1u) << 8));
	uint xinc = uint(m0), yinc = uint(m2);
	if (hflip) {
		x += 255u * xinc;
		y += 255u * yinc;
		xinc = 0u - xinc;
		yinc = 0u - yinc;
	}
	x += col * xinc;
	y += col * yinc;
	uint xi = x >> 8, yi = y >> 8;
	uint tilenum = vramAt((((yi & 0x3FFu) >> 3) << 7) | ((xi & 0x3FFu) >> 3)) & 0xFFu;
	uint tiledata = (vramAt((tilenum << 6) + ((yi & 0x7u) << 3) + (xi & 0x7u)) >> 8) & 0xFFu;
	if (size && ((xi | yi) & ~0x3FFu) != 0u) {
		tiledata = fill ? (vramAt(((yi & 0x7u) << 3) + (xi & 0x7u)) >> 8) & 0xFFu : 0u;
	}
	return tiledata;
}

uint m7Color(uint pix) {
	return (cgwsel() & 0x01u) != 0u ? dirColor(pix, 0u) : cg(pix);
}

void prio(inout uint main, inout uint sub, uint np, uint nps, bool subUnique) {
	if ((np & 0xFFu) > (main & 0xFFu)) {
		main = np;
	}
	if (subUnique) {
		if ((nps & 0xFFFFu) > (sub & 0xFFFFu)) {
			sub = nps;
		}
	} else if ((np & 0xFFFFu) > (sub & 0xFFFFu)) {
		sub = np;
	}
}

// BG layer n's windowed pixels at a console column, as the row's mode has them, or 0 if the mode has no
// such layer. Mode 5 has two per column: x is the even one, for the sub screen, and y the odd one, for the
// main screen. Other modes have one, in x. This is mixColumn's part of MixLayersSub for the layer.
uvec2 layerPixel(uint n, uint col) {
	uint mode = modeNumber();
	if (mode == 1u) {
		if (n == 0u) {
			return uvec2(bgLayer(0u, col, 4u, false, false, prioBits(0x00B00080u, 0u)), 0u);
		} else if (n == 1u) {
			return uvec2(bgLayer(1u, col, 4u, false, false, prioBits(0x00A00070u, 1u)), 0u);
		} else if (n == 2u) {
			return uvec2(bgLayer(2u, col, 2u, false, false, prioBits(0x00500020u + ((bgMode() & 0x8u) << 20), 2u)), 0u);
		}
	} else if (mode == 0u) {
		uint prio0 = n == 0u ? 0x00B00080u : n == 1u ? 0x00A00070u : n == 2u ? 0x00500020u : 0x00400010u;
		return uvec2(bgLayer(n, col, 2u, true, false, prioBits(prio0, n)), 0u);
	} else if ((mode & 3u) == 2u) {
		if (n < 2u) {
			return uvec2(bgLayer(n, col, 4u, false, true, prioBits(n == 0u ? 0x00A00040u : 0x00800020u, n)), 0u);
		}
	} else if (mode == 3u) {
		if (n < 2u) {
			return uvec2(bgLayer(n, col, n == 0u ? 8u : 4u, false, false, prioBits(n == 0u ? 0x00A00040u : 0x00800020u, n)), 0u);
		}
	} else if (mode == 4u) {
		if (n < 2u) {
			return uvec2(bgLayer(n, col, n == 0u ? 8u : 2u, false, true, prioBits(n == 0u ? 0x00A00040u : 0x00800020u, n)), 0u);
		}
	} else if (mode == 5u) {
		if (n < 2u) {
			uint bpp = n == 0u ? 4u : 2u, p = prioBits(n == 0u ? 0x00A00040u : 0x00800020u, n);
			return uvec2(bgHires(n, 2u * col, bpp, p), bgHires(n, 2u * col + 1u, bpp, p));
		}
	} else if (mode == 7u) {
		uint size = (mosaic() >> 4) + 1u;
		bool mosaicX = (mosaic() & 0xF0u) != 0u;
		if (n == 0u) {
			uint src0 = mosaicX && (mosaic() & 0x1u) != 0u ? col - col % size : col;
			uint p0 = prioBits(0x0040u, 0u) & 0xFFFFu;
			uint pix0 = m7Pixel(src0);
			return uvec2(((m7Color(pix0) << 16) | (pix0 != 0u ? p0 : 0u)) & layerMask(0u, col), 0u);
		} else if (n == 1u && (screenMode() & 0x40u) != 0u) {
			uint src1 = mosaicX && (mosaic() & 0x2u) != 0u ? col - col % size : col;
			uint p1 = prioBits(0x00800020u, 1u);
			uint pix1 = m7Pixel(src1);
			uint low = pix1 & 0x7Fu;
			return uvec2(((m7Color(low) << 16) | (low != 0u ? ((p1 >> ((pix1 & 0x80u) >> 3)) & 0xFFFFu) : 0u)) & layerMask(1u, col), 0u);
		}
	}
	return uvec2(0u);
}

// A layer's pixels at a column as the layer and sprite passes left them. Layer 4 is the sprites.
uvec2 layerAt(uint n, uint col) {
	return texelFetch(layerTex, ivec2(int(n * 256u + col), row), 0).rg;
}

// Mixes the layers' pixels into the main and sub screens' pixels at a console column (MixLayersSub), then
// applies the color window to the main screen.
uvec2 mixColumn(uint col) {
	uint mode = modeNumber();
	int hrop = mode == 5u ? 1 : (screenMode() & 0x08u) != 0u ? -1 : 0;
	uint main = (cg(0u) << 16) | ((cgadsub() >> 5) & 1u) | 2u | 0x808u;
	uint sub = hrop != 0 ? (cg(0u) << 16) : ((fixedColor() << 16) | ((cgwsel() & 0x2u) == 0u ? 0xF002u : 0u));
	sub |= 0x808u;
	prio(main, sub, layerAt(4u, col).x, 0u, false);
	uint count = mode == 0u ? 4u : mode == 1u ? 3u : mode == 7u && (screenMode() & 0x40u) == 0u ? 1u : 2u;
	for (uint n = 0u; n < count; ++n) {
		uvec2 l = layerAt(n, col);
		if (mode == 5u) {
			prio(main, sub, l.y, l.x, true);
		} else {
			prio(main, sub, l.x, 0u, false);
		}
	}
	main &= colorWindowMask(col);
	return uvec2(main, sub);
}

uint cmath(uint a, uint b, bool halved, bool subtract) {
	if (halved) {
		if (subtract) {
			uint diff = a - b + 0x8420u;
			uint borrow = (diff - ((a ^ b) & 0x8420u)) & 0x8420u;
			return (((diff - borrow) & (borrow - (borrow >> 5))) & 0x7BDEu) >> 1;
		}
		return ((a + b) - ((a ^ b) & 0x0421u)) >> 1;
	}
	if (subtract) {
		uint diff = a - b + 0x8420u;
		uint borrow = (diff - ((a ^ b) & 0x8420u)) & 0x8420u;
		return (diff - borrow) & (borrow - (borrow >> 5));
	}
	uint sum = a + b;
	uint carry = (sum - ((a ^ b) & 0x421u)) & 0x8420u;
	return (sum - carry) | (carry - (carry >> 5));
}

void main() {
	uint col = uint(gl_FragCoord.x);
	row = int(gl_FragCoord.y);
	bool odd = (row & 1) != 0;
	for (int i = 0; i < 4; ++i) {
		W[i] = odd ? v0[i] : w0[i], W[4 + i] = odd ? v1[i] : w1[i], W[8 + i] = odd ? v2[i] : w2[i], W[12 + i] = odd ? v3[i] : w3[i];
		W[16 + i] = odd ? v4[i] : w4[i];
	}
	uint flags = W[15];
	if (STAGE != STAGE_MIX) {
		// Layer and sprite pixels stay empty on rows the CPU drew and on blank rows.
		if ((flags & ((1u << 19) | (1u << 17))) != 0u) {
			canvas = uvec2(0u);
			return;
		}
		// A layer on neither screen never wins a pixel, because prioBits clears its priority bits.
		if (STAGE == STAGE_LAYER ? (((msEnable() | ssEnable()) >> LAYER) & 1u) == 0u : spriteCount() == 0u) {
			canvas = uvec2(0u);
			return;
		}
		vramRow = W[18] * 128u;
		cgramRow = int(W[19]);
		canvas = STAGE == STAGE_OBJ ? uvec2(objPixel(col - 1024u), 0u) : layerPixel(LAYER, col - LAYER * 256u);
		return;
	}
	if ((flags & (1u << 19)) != 0u) {
		canvas = texelFetch(cpuRows, ivec2(int(col), row), 0).rg;
		return;
	}
	if ((flags & (1u << 17)) != 0u) {
		canvas = uvec2(brightness());
		return;
	}
	vramRow = W[18] * 128u;
	cgramRow = int(W[19]);
	uint mode = modeNumber();
	uint cm = (cgadsub() >> 6) & 0x3u;
	bool subtract = (cm & 0x2u) != 0u;
	bool anyHires = mode == 5u || mode == 6u || (screenMode() & 0x08u) != 0u;
	// This column's screens, and in hi-res the previous column's too. It's a loop so that mixColumn's code is
	// only generated once.
	uvec2 ms = uvec2(0u), prev = uvec2(0u);
	for (int k = anyHires && col > 0u ? 1 : 0; k >= 0; --k) {
		uvec2 at = mixColumn(col - uint(k));
		if (k == 0) {
			ms = at;
		} else {
			prev = at;
		}
	}
	if (!anyHires) {
		uint value = ms.x >> 16;
		if ((ms.x & 1u) != 0u) {
			bool halved = (cm & 0x1u) != 0u && (ms.x & ms.y & 2u) != 0u;
			value = cmath(value, (ms.y >> 16) & 0xFFFFu, halved, subtract);
		}
		canvas = uvec2((value & 0x7FFFu) | brightness());
	} else {
		bool addSub = (cgwsel() & 0x2u) != 0u;
		uint mainColor = (ms.x & 2u) != 0u ? ms.x >> 16 : 0u;
		uint subColor = ms.y >> 16;
		uint outMain = mainColor, outSub = (prev.x & 2u) != 0u ? subColor : 0u;
		if ((ms.x & 1u) != 0u) {
			bool withSub = addSub && (ms.y & 0x8u) == 0u;
			bool halved = (cm & 0x1u) != 0u && (ms.x & 2u) != 0u && (withSub || !addSub);
			outMain = cmath(mainColor, withSub ? subColor : fixedColor(), halved, subtract);
		}
		if ((prev.x & 1u) != 0u) {
			bool withMain = addSub && (prev.y & 0x8u) == 0u;
			bool halved = (cm & 0x1u) != 0u && (prev.x & 2u) != 0u && (withMain || !addSub);
			outSub = cmath(outSub, withMain ? prev.x >> 16 : fixedColor(), halved, subtract);
		}
		canvas = uvec2(outSub & 0x7FFFu, outMain & 0x7FFFu) | brightness();
	}
	if ((flags & (1u << 18)) != 0u && col == 0u) {
		canvas.x = brightness();
	}
}
