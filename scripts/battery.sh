#!/usr/bin/env bash
# Show the battery level of both moNa2 halves over Bluetooth (Linux / BlueZ).
#
# The right half (split central) exposes two Battery Services: its own level, and the left half's
# level proxied under a "Peripheral 0" label (CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_PROXY).
# BlueZ/UPower only surface the first one, so this reads both straight from BlueZ's GATT objects.
#
# Usage: scripts/battery.sh [--json] [device-name]      (device-name defaults to "mona2")
#   --json   one line of Waybar custom-module JSON: {"text","tooltip","class","percentage"}
# Needs: busctl (systemd). The keyboard must be paired and connected to this computer over Bluetooth.
# Note: a half plugged into USB is charging, so its reading is higher than its real level.
set -uo pipefail

json=0
name=mona2
for a in "$@"; do
  case $a in
    --json) json=1 ;;
    -h|--help) sed -n '2,11p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) name=$a ;;
  esac
done

bus() { busctl --system "$@" 2>/dev/null; }
# "ay 3 82 105 103" -> "Rig" ; "y 95" / "ay 1 95" -> 95
bytes_to_str() { local s="" b; for b in "${@:3}"; do s+=$(printf "\\x$(printf %x "$b")"); done; printf %s "$s"; }
prop() { bus get-property org.bluez "$1" "$2" "$3" | cut -d' ' -f2- | sed 's/^"//; s/"$//'; }

out() { # text, tooltip, class, percentage
  if ((json)); then
    printf '{"text":"%s","tooltip":"%s","class":"%s","percentage":%s}\n' "$1" "$2" "$3" "${4:-0}"
  else
    printf '%b\n' "$2"
  fi
}
fail() { out "$@"; ((json)) && exit 0 || exit 1; }   # Waybar hides a module whose script exits non-zero

objects=$(bus tree org.bluez --list)
dev=""
for d in $(grep -E '^/org/bluez/hci[0-9]+/dev_[0-9A-F_]+$' <<<"$objects"); do
  [[ $(prop "$d" org.bluez.Device1 Name) == "$name" ]] || continue
  dev=$d
  [[ $(prop "$d" org.bluez.Device1 Connected) == true ]] && break
done

if [[ -z $dev ]]; then
  fail "⌨ —" "$name: not paired with this computer" disconnected 0
fi
if [[ $(prop "$dev" org.bluez.Device1 Connected) != true ]]; then
  fail "⌨ —" "$name: not connected over Bluetooth" disconnected 0
fi

labels=() levels=()
for c in $(grep -E "^$dev/service[0-9a-f]+/char[0-9a-f]+$" <<<"$objects"); do
  [[ $(prop "$c" org.bluez.GattCharacteristic1 UUID) == 00002a19-* ]] || continue   # Battery Level
  read -ra v <<<"$(bus call org.bluez "$c" org.bluez.GattCharacteristic1 ReadValue 'a{sv}' 0)"
  [[ ${v[1]:-0} -ge 1 ]] || continue
  label=""
  for d in $(grep -E "^$c/desc[0-9a-f]+$" <<<"$objects"); do
    [[ $(prop "$d" org.bluez.GattDescriptor1 UUID) == 00002901-* ]] || continue     # User Description
    read -ra u <<<"$(bus call org.bluez "$d" org.bluez.GattDescriptor1 ReadValue 'a{sv}' 0)"
    label=$(bytes_to_str "${u[@]}")
  done
  case $label in
    "")           label="right" ;;   # the central's own Battery Service has no description
    "Peripheral 0") label="left" ;;
  esac
  labels+=("$label") levels+=("${v[2]}")
done

if ((${#levels[@]} == 0)); then
  fail "⌨ ?" "$name: connected, but no battery level found" disconnected 0
fi

text="⌨" tooltip="" min=100
for i in "${!levels[@]}"; do
  l=${labels[$i]} p=${levels[$i]}
  [[ $l == right || $l == left ]] && short=${l:0:1} || short=$l
  if ((p == 0)); then   # ZMK reports 0 while the peripheral is disconnected
    text+=" ${short^^} —"; tooltip+="$name $l: not connected\n"; continue
  fi
  text+=" ${short^^} $p%"
  tooltip+=$(printf '%s %-6s %3d%%' "$name" "$l:" "$p")"\n"
  ((p < min)) && min=$p
done
tooltip=${tooltip%\\n}

class=ok
((min <= 20)) && class=low
((min <= 10)) && class=critical
out "$text" "$tooltip" "$class" "$min"
