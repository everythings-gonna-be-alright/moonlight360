	.section .rodata
	.macro clip name, path
	.balign 64
	.globl \name\()_start
\name\()_start:
	.incbin "\path"
	.globl \name\()_end
\name\()_end:
	.space 64	/* AV_INPUT_BUFFER_PADDING_SIZE */
	.endm
	clip airplay, CLIP_AIRPLAY
	clip x264_lean, CLIP_X264_LEAN
	clip x264_cavlc, CLIP_X264_CAVLC
	clip x264_cabac, CLIP_X264_CABAC
	clip mpeg2, CLIP_MPEG2
