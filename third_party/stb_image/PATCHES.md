# Changes to stb_image.h

stb_image.h is nothings/stb@21866938dc82 (stb_image v2.34) with these changes, made by
tools/stb_image.py (`update` writes them, `check` verifies them; do not edit the file by hand):

1. A `STBI_YIELD()` macro after `#ifdef STB_IMAGE_IMPLEMENTATION` (`((void)0)` unless the
   includer defines it; lib/image/image.c makes it give up the CPU every few milliseconds).
2. `STBI_YIELD();` at the start of the 10 row loops of the JPEG and PNG decoders and of the
   format conversion.
3. A call every 8192 symbols in the inflate loop (`stbi__parse_huffman_block`).

Why: the kernel's threads are cooperative and cover art is decoded while music plays.
