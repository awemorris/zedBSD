#!/bin/sh
# Host tests for StratoHAL's Ogg Vorbis decoder (vorbis.c) and wave.c integration.
# Run from the repository root:
#   sh userland/desktop/libstrato/strato/tests/vorbis-decode-test.sh [OUT]

set -eu

out=${1:-build/tmp/vorbis-decode-test}
case "$out" in
/*) ;;
*) out="$PWD/$out" ;;
esac

src=userland/desktop/libstrato/strato/src
inc=userland/desktop/libstrato/strato/include
tests=userland/desktop/libstrato/strato/tests
game=userland/desktop/suika3/suika3/game
tmp=$out/tmp

mkdir -p "$out" "$tmp"
TMPDIR="$tmp"
export TMPDIR

# Generate ffmpeg reference PCM for the 9 game .ogg fixtures.
gen_ref() {
	name=$1
	ogg=$2
	if [ ! -f "$out/$name.s16" ]; then
		ffmpeg -loglevel error -y -i "$ogg" -f s16le -acodec pcm_s16le "$out/$name.s16"
	fi
}

gen_ref "game_afternoon2" "$game/sound/bgm/afternoon2.ogg"
gen_ref "game_start" "$game/sound/bgm/start.ogg"
gen_ref "game_click" "$game/sound/se/click.ogg"
gen_ref "game_voice_001" "$game/sound/voice/001.ogg"
gen_ref "game_voice_002" "$game/sound/voice/002.ogg"
gen_ref "game_voice_003" "$game/sound/voice/003.ogg"
gen_ref "game_voice_004" "$game/sound/voice/004.ogg"
gen_ref "game_voice_005" "$game/sound/voice/005.ogg"
gen_ref "game_button" "$game/system/choose/button.ogg"

# Generate synthetic q0, q10, mono, and 48 kHz sine & noise Ogg Vorbis fixtures and references.
gen_synth() {
	name=$1
	src_filter=$2
	channels=$3
	rate=$4
	quality=$5
	if [ ! -f "$out/$name.ogg" ]; then
		ffmpeg -loglevel error -y -f lavfi -i "$src_filter" -ac "$channels" -ar "$rate" \
			-c:a libvorbis -q:a "$quality" "$out/$name.ogg"
	fi
	if [ ! -f "$out/$name.s16" ]; then
		ffmpeg -loglevel error -y -i "$out/$name.ogg" -f s16le -acodec pcm_s16le "$out/$name.s16"
	fi
}

gen_synth "gen_q0_sine" "sine=frequency=440:duration=2.0:sample_rate=44100" 2 44100 0
gen_synth "gen_q0_noise" "anoisesrc=color=white:duration=2.0:sample_rate=44100:amplitude=0.3" 2 44100 0
gen_synth "gen_q10_sine" "sine=frequency=440:duration=2.0:sample_rate=44100" 2 44100 10
gen_synth "gen_q10_noise" "anoisesrc=color=white:duration=2.0:sample_rate=44100:amplitude=0.3" 2 44100 10
gen_synth "gen_mono_sine" "sine=frequency=440:duration=2.0:sample_rate=44100" 1 44100 4
gen_synth "gen_mono_noise" "anoisesrc=color=white:duration=2.0:sample_rate=44100:amplitude=0.3" 1 44100 4
gen_synth "gen_48k_sine" "sine=frequency=440:duration=2.0:sample_rate=48000" 2 48000 5
gen_synth "gen_48k_noise" "anoisesrc=color=white:duration=2.0:sample_rate=48000:amplitude=0.3" 2 48000 5

if [ ! -f "$out/loop_tagged.ogg" ]; then
	ffmpeg -loglevel error -y -f lavfi -i "sine=frequency=440:duration=2.0:sample_rate=48000" \
		-ac 2 -ar 48000 -c:a libvorbis -q:a 4 \
		-metadata LOOPSTART=1000 -metadata LOOPLENGTH=2000 \
		"$out/loop_tagged.ogg"
fi

cc -std=gnu17 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
	-DHAL_TARGET_ZEDBSD -DHAL_USE_OWN_VORBIS \
	-I. -I"$inc" -I"$src" \
	"$src/vorbis/bits.c" \
	"$src/vorbis/ogg.c" \
	"$src/vorbis/codebook.c" \
	"$src/vorbis/floor.c" \
	"$src/vorbis/mdct.c" \
	"$src/vorbis/residue.c" \
	"$src/vorbis/setup.c" \
	"$src/vorbis/vorbis.c" \
	"$src/wave.c" \
	"$tests/vorbis-decode-test.c" \
	-lm -o "$out/vorbis-decode-test"

timeout 60 "$out/vorbis-decode-test" "$out" "$game"
