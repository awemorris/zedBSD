# The source list of libmedia, read by its Makefile and apps/browser/win32/Makefile.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
# The files every codec uses are at the top; the others are in a directory, by codec.  A file
# includes a file of another directory by its path from the top of the tree.
#   aac/    the AAC decoder and encoder
#   audio/  the converter the sound codecs share
#   flac/   FLAC
#   h264/   H.264, on the CPU and through Vulkan Video
#   h265/   H.265, on the CPU and through Vulkan Video
#   mp3/    MPEG audio Layer III
#   opus/   the Opus decoder
#   pcm/    PCM
#   sbc/    SBC
#   video/  what the video codecs share
#   vp9/    VP9 frame headers and references, and VP9 through Vulkan Video
# Its operating-system layer on a POSIX system (the Windows build has media-os-win32.c in its place).
LIBMEDIA_OS_SOURCES := userland/desktop/libmedia/media-os-posix.c
LIBMEDIA_SOURCES := $(LIBMEDIA_OS_SOURCES) userland/desktop/libmedia/engine.c userland/desktop/libmedia/decoder.c \
	userland/desktop/libmedia/bitstream.c userland/desktop/libmedia/video/picture.c \
	userland/desktop/libmedia/video/picture-neon.c \
	userland/desktop/libmedia/h264/h264.c userland/desktop/libmedia/h264/h264-dpb.c \
	userland/desktop/libmedia/h264/vkvideo.c userland/desktop/libmedia/video/vkvideo-runtime.c \
	userland/desktop/libmedia/encoder.c \
	userland/desktop/libmedia/h264/vkvideo-enc.c \
	userland/desktop/libmedia/h264/h264sw-enc.c \
	userland/desktop/libmedia/h264/h264enc-band.c \
	userland/desktop/libmedia/h264/h264enc-bits.c \
	userland/desktop/libmedia/h264/h264enc-mb.c \
	userland/desktop/libmedia/h264/h264enc-rate.c \
	userland/desktop/libmedia/h264/h264enc-residual.c \
	userland/desktop/libmedia/h265/vkvideo-h265.c userland/desktop/libmedia/h265/h265-stream.c \
	userland/desktop/libmedia/h265/h265-dpb.c userland/desktop/libmedia/h265/h265-std.c \
	userland/desktop/libmedia/h265/h265sw-nal.c userland/desktop/libmedia/h265/h265sw-poc.c \
	userland/desktop/libmedia/h265/h265sw-ps.c userland/desktop/libmedia/h265/h265sw-rps.c \
	userland/desktop/libmedia/h265/h265sw-scaling.c userland/desktop/libmedia/h265/h265sw-slice.c \
	userland/desktop/libmedia/h265/h265sw-vui.c \
	userland/desktop/libmedia/bits.c userland/desktop/libmedia/aac/aac-input.c \
	userland/desktop/libmedia/aac/aac-huffman.c userland/desktop/libmedia/aac/aac-codec.c \
	userland/desktop/libmedia/aac/aac-bands.c userland/desktop/libmedia/aac/aac-frame.c \
	userland/desktop/libmedia/aac/aac-synth.c userland/desktop/libmedia/aac/aac.c userland/desktop/libmedia/audio/sound.c \
	userland/desktop/libmedia/audio/downmix.c userland/desktop/libmedia/pcm/pcm.c \
	userland/desktop/libmedia/sbc/sbc.c userland/desktop/libmedia/aac/aac-encode.c \
	userland/desktop/libmedia/video/vcodec-bitreader.c userland/desktop/libmedia/video/vcodec-nal.c \
	userland/desktop/libmedia/video/vcodec-cabac.c userland/desktop/libmedia/h264/h264sw-nal.c \
	userland/desktop/libmedia/h264/h264sw-tables.c userland/desktop/libmedia/h264/h264sw-ps.c \
	userland/desktop/libmedia/h264/h264sw-slice.c userland/desktop/libmedia/h264/h264sw-frame.c \
	userland/desktop/libmedia/h264/h264sw-poc.c userland/desktop/libmedia/h264/h264sw-dpb.c \
	userland/desktop/libmedia/h264/h264sw-reflist.c userland/desktop/libmedia/h264/h264sw-mb.c \
	userland/desktop/libmedia/h264/h264sw-cavlc.c userland/desktop/libmedia/h264/h264sw-cabac.c \
	userland/desktop/libmedia/h264/h264sw-cabac-init.c \
	userland/desktop/libmedia/h264/h264sw-cabac-se.c userland/desktop/libmedia/h264/h264sw-macroblock.c \
	userland/desktop/libmedia/h264/h264sw-transform.c userland/desktop/libmedia/h264/h264sw-intra.c \
	userland/desktop/libmedia/h264/h264sw-mvpred.c userland/desktop/libmedia/h264/h264sw-direct.c \
	userland/desktop/libmedia/h264/h264sw-interp.c userland/desktop/libmedia/h264/h264sw-weight.c \
	userland/desktop/libmedia/h264/h264sw-dsp.c \
	userland/desktop/libmedia/h264/h264sw-dsp-neon-inter.c \
	userland/desktop/libmedia/h264/h264sw-dsp-neon-residual.c \
	userland/desktop/libmedia/h264/h264sw-dsp-neon-deblock.c \
	userland/desktop/libmedia/h264/h264sw-recon.c userland/desktop/libmedia/h264/h264sw-recon-prepare.c \
	userland/desktop/libmedia/h264/h264sw-recon-samples.c userland/desktop/libmedia/h264/h264sw-deblock.c \
	userland/desktop/libmedia/h264/h264sw-decoder.c userland/desktop/libmedia/h264/h264sw-backend.c \
	userland/desktop/libmedia/h264/h264sw-gpu.c userland/desktop/libmedia/h264/h264sw-gpu-vulkan.c \
	userland/desktop/mediafile/mediafile.c userland/desktop/mediafile/mp4.c userland/desktop/mediafile/mkv.c \
	userland/desktop/mediafile/matroska.c userland/desktop/mediafile/webm-stream.c \
	userland/desktop/mediafile/mp4-box.c userland/desktop/mediafile/fragments.c userland/desktop/mediafile/mp4-write.c \
	userland/desktop/mediafile/ts.c userland/desktop/mediafile/ogg.c userland/desktop/mediafile/avi.c \
	userland/desktop/mediafile/wav.c userland/desktop/mediafile/mp3.c \
	userland/desktop/mediafile/flac.c userland/desktop/libmedia/flac/flac-header.c \
	userland/desktop/libmedia/flac/flac-frame.c userland/desktop/libmedia/flac/flac-decoder.c \
	userland/desktop/libmedia/mp3/mp3-header.c userland/desktop/libmedia/mp3/mp3-tables.c \
	userland/desktop/libmedia/mp3/mp3-frame.c userland/desktop/libmedia/mp3/mp3-lines.c \
	userland/desktop/libmedia/mp3/mp3-synth.c userland/desktop/libmedia/mp3/mp3-decoder.c \
	userland/desktop/libmedia/opus/opus-range.c userland/desktop/libmedia/opus/opus-packet.c \
	userland/desktop/libmedia/opus/opus-silk-tables.c \
	userland/desktop/libmedia/opus/opus-silk-lpc.c \
	userland/desktop/libmedia/opus/opus-silk-read.c \
	userland/desktop/libmedia/opus/opus-silk.c \
	userland/desktop/libmedia/opus/opus-silk-synth.c \
	userland/desktop/libmedia/opus/opus-silk-resample.c \
	userland/desktop/libmedia/opus/opus-celt-tables.c userland/desktop/libmedia/opus/opus-celt-bits.c \
	userland/desktop/libmedia/opus/opus-celt-synth.c userland/desktop/libmedia/opus/opus-celt-bands.c \
	userland/desktop/libmedia/opus/opus-celt.c \
	userland/desktop/libmedia/opus/opus-frame.c \
	userland/desktop/libmedia/opus/opus-streams.c \
	userland/desktop/libmedia/opus/opus-decoder.c \
	userland/desktop/libmedia/vp9/vp9-header.c userland/desktop/libmedia/vp9/vp9-references.c \
	userland/desktop/libmedia/vp9/vkvideo-vp9.c
