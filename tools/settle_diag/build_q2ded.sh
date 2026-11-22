#!/usr/bin/env bash
# Build headless q2ded (Linux dedicated) with in-tree tickpace — no GLFW/client GL.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
ODIR="$ROOT/builddir/ded"
OUT="$ROOT/q2ded"
GAME_SO="$ROOT/baseq2/gamex86_64.so"
BASE_CFLAGS=(-D__linux__ -std=gnu89 -c -g -w -Dstricmp=strcasecmp -DC_ONLY -DDEDICATED_ONLY)

mkdir -p "$ODIR"

cc_exe_o() {
	local src="$1"
	local out="$ODIR/$(basename "${src%.c}.o")"
	if [[ "$src" -nt "$out" || ! -f "$out" ]]; then
		cc "${BASE_CFLAGS[@]}" -o "$out" "$src"
	fi
	echo "$out"
}

cc_game_o() {
	local src="$1"
	local out="$ODIR/$(basename "${src%.c}.o")"
	if [[ "$src" -nt "$out" || ! -f "$out" ]]; then
		cc "${BASE_CFLAGS[@]}" -fPIC -o "$out" "$src"
	fi
	echo "$out"
}

OBJS=()
for f in \
	"$ROOT/qcommon/cmd.c" "$ROOT/qcommon/cmodel.c" "$ROOT/qcommon/common.c" \
	"$ROOT/qcommon/crc.c" "$ROOT/qcommon/cvar.c" "$ROOT/qcommon/files.c" \
	"$ROOT/qcommon/md4.c" "$ROOT/qcommon/net_chan.c" "$ROOT/qcommon/pmove.c" \
	"$ROOT/server/sv_ccmds.c" "$ROOT/server/sv_ents.c" "$ROOT/server/sv_game.c" \
	"$ROOT/server/sv_init.c" "$ROOT/server/sv_main.c" "$ROOT/server/sv_send.c" \
	"$ROOT/server/sv_user.c" "$ROOT/server/sv_world.c" "$ROOT/server/tickpace.c" \
	"$ROOT/linux/sys_linux.c" "$ROOT/linux/net_udp.c" "$ROOT/linux/glob.c" \
	"$ROOT/linux/q_shlinux.c" "$ROOT/linux/q_shlinux2.c" \
	"$ROOT/game/q_shared.c" \
	"$ROOT/null/cl_null.c" "$ROOT/null/cd_null.c"
do
	OBJS+=("$(cc_exe_o "$f")")
done

GAME_OBJS=()
for f in \
	"$ROOT/game/g_ai.c" "$ROOT/game/g_cmds.c" "$ROOT/game/g_chase.c" "$ROOT/game/g_combat.c" \
	"$ROOT/game/g_func.c" "$ROOT/game/g_items.c" "$ROOT/game/g_main.c" "$ROOT/game/g_misc.c" \
	"$ROOT/game/g_monster.c" "$ROOT/game/g_phys.c" "$ROOT/game/g_save.c" "$ROOT/game/g_spawn.c" \
	"$ROOT/game/g_svcmds.c" "$ROOT/game/g_target.c" "$ROOT/game/g_trigger.c" "$ROOT/game/g_turret.c" \
	"$ROOT/game/g_utils.c" "$ROOT/game/g_weapon.c" "$ROOT/game/m_actor.c" "$ROOT/game/m_berserk.c" \
	"$ROOT/game/m_boss2.c" "$ROOT/game/m_boss3.c" "$ROOT/game/m_boss31.c" "$ROOT/game/m_boss32.c" \
	"$ROOT/game/m_brain.c" "$ROOT/game/m_chick.c" "$ROOT/game/m_flash.c" "$ROOT/game/m_flipper.c" \
	"$ROOT/game/m_float.c" "$ROOT/game/m_flyer.c" "$ROOT/game/m_gladiator.c" "$ROOT/game/m_gunner.c" \
	"$ROOT/game/m_hover.c" "$ROOT/game/m_infantry.c" "$ROOT/game/m_insane.c" "$ROOT/game/m_medic.c" \
	"$ROOT/game/m_move.c" "$ROOT/game/m_mutant.c" "$ROOT/game/m_parasite.c" "$ROOT/game/m_soldier.c" \
	"$ROOT/game/m_supertank.c" "$ROOT/game/m_tank.c" "$ROOT/game/p_client.c" "$ROOT/game/p_hud.c" \
	"$ROOT/game/p_trail.c" "$ROOT/game/p_view.c" "$ROOT/game/p_weapon.c"
do
	GAME_OBJS+=("$(cc_game_o "$f")")
done

QSO="$ODIR/q_shared_game.o"
if [[ "$ROOT/game/q_shared.c" -nt "$QSO" || ! -f "$QSO" ]]; then
	cc "${BASE_CFLAGS[@]}" -fPIC -o "$QSO" "$ROOT/game/q_shared.c"
fi
if [[ ! -f "$GAME_SO" || "$GAME_SO" -ot "$QSO" ]]; then
	cc -shared -o "$GAME_SO" "$QSO" "${GAME_OBJS[@]}" -lm
fi

cc -o "$OUT" "${OBJS[@]}" -ldl -lm
echo "built $OUT and $GAME_SO"
