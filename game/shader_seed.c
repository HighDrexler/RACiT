/* shader_seed.bin (tools/ps3recomp/libs/video/rsx_shader_seed.h): the shader pairs and pipeline states the recorded
 * lists of all machines know, for rsx_vulkan_backend.c (RACACIT_SHADER_SEED). Made by the port's work folder script
 * mkseed.py from programlist.bin / pipelinelist.bin files; it holds program bytes, not shader text, so it stays good
 * when the text changes and has to be made again only when RSX_PROG_INPUTS_VERSION goes up. */
#if defined(__ELF__) && defined(RACACIT_SHADER_SEED_FILE)
__asm__(".pushsection .rodata.racacit_shader_seed,\"a\"\n"
        ".globl g_racacit_shader_seed\n.globl g_racacit_shader_seed_end\n"
        ".p2align 4\n"
        "g_racacit_shader_seed:\n"
        ".incbin \"" RACACIT_SHADER_SEED_FILE "\"\n"
        "g_racacit_shader_seed_end:\n"
        ".byte 0\n"
        ".popsection\n");
#endif
extern int g_racacit_shader_seed_unit;
int g_racacit_shader_seed_unit;   /* (a unit is never empty) */
