// SPDX-License-Identifier: GPL-3.0-or-later
// readBGByte(engine, address) is supplied by the backend. The result holds
// the palette index (or RGB555 word), palette bank, and coverage.
int readBGWord(int engine, int address)
{
    return readBGByte(engine, address) | (readBGByte(engine, address+1) << 8);
}

ivec3 sampleBGSource(int engine, ivec2 p, ivec2 size, int type, int mapBase, int tileBase, bool extendedPalette)
{
    int linear = p.y * size.x + p.x;
    if (type == 5)
    {
        int color = readBGWord(engine, mapBase + 2*linear);
        return ivec3(color, 0, color >> 15);
    }
    if (type == 4)
    {
        int index = readBGByte(engine, mapBase + linear);
        return ivec3(index, 0, int(index != 0));
    }

    ivec2 tile = p >> 3;
    int mapIndex = tile.y * (size.x >> 3) + tile.x;
    if (type < 2)
    {
        int block = (tile.y >> 5) * (size.x >> 8) + (tile.x >> 5);
        mapIndex = block * 1024 + (tile.y & 31)*32 + (tile.x & 31);
    }
    int entry = type == 2 ? readBGByte(engine, mapBase + mapIndex)
                          : readBGWord(engine, mapBase + 2*mapIndex);
    ivec2 within = p & 7;
    if ((entry & 1024) != 0) within.x ^= 7;
    if ((entry & 2048) != 0) within.y ^= 7;
    int offset = (entry & 1023)*64 + within.y*8 + within.x;
    if (type == 0)
    {
        int index = (readBGByte(engine, tileBase + (offset >> 1)) >> ((offset & 1)*4)) & 15;
        return ivec3((entry >> 12)*16 + index, 0, int(index != 0));
    }
    int index = readBGByte(engine, tileBase + offset);
    return ivec3(index, extendedPalette ? entry >> 12 : 0, int(index != 0));
}
