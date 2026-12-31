# Optional accelerator for patch_nso.py on macOS.
librewrite_scan.dylib: rewrite_scan.c Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) -O3 -Wall -Wextra -std=c11 -dynamiclib -pthread $< -o $@

# 32-bit games: the translator as arm32_module.py loads it on the Mac.
libnxarm32.dylib: arm32_xlate.c arm32_thumb.h arm32_dsp.h arm32_neon.h ../../runtime/guest/arm32.h ../../runtime/files/lz4_block.h Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) -O2 -Wall -Wno-unused-function -std=gnu11 -DARM32_LIBRARY -I../../runtime -dynamiclib $< -o $@
