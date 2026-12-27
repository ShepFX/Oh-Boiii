#!/usr/bin/env bash
# Turns fsr1.hlsl into fsr1_bytecode.hpp. Needs the Windows SDK's fxc: set FXC
# to run it, through Wine if this isn't Windows.
set -euo pipefail
cd "$(dirname "$0")"

fxc="${FXC:-fxc.exe}"
out="fsr1_bytecode.hpp"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

{
	echo "// Generated from fsr1.hlsl by compile.sh"
	echo "#pragma once"
	echo
	echo "#include <cstdint>"
	echo
	echo "namespace fsr::shaders {"
	for shader in vs_main:vs_5_0 ps_easu:ps_5_0 ps_rcas:ps_5_0; do
		name="${shader%:*}"
		$fxc -nologo -O3 -Qstrip_reflect -Qstrip_debug -T "${shader#*:}" -E "$name" \
			-Fo "$tmp/$name.cso" fsr1.hlsl >&2
		echo "inline constexpr uint8_t ${name}[] = {"
		od -An -v -tx1 "$tmp/$name.cso" | sed "s/ \(..\)/0x\1, /g; s/ $//"
		echo "};"
	done
	echo "} // namespace fsr::shaders"
} >"$tmp/$out"
mv "$tmp/$out" "$out"
clang-format -i "$out"
