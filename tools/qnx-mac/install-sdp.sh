#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# install-sdp.sh - one-time install of QNX Software Center + SDP 8.0 into the
# `qnx-home` Docker volume. Runs INSIDE the x86_64 container; start it with
# tools/qnx-mac/setup.sh install (which prompts for credentials without echo).
#
# Needs (from the environment):
#   QSC_RUN   path to the QNX Software Center Linux installer (qnx-setup-*-linux.run)
#   QNX_USER, QNX_PASS   your myQNX login
#   QNX_KEY   optional license key; if empty, the license deployed to the account is activated
#
# The myQNX password is passed to qnxsoftwarecenter_clt on its command line
# (that's the only documented way), so it is visible to processes inside this
# short-lived container while the install runs. Nothing is written to disk.
#
set -euo pipefail
: "${QSC_RUN:?QSC_RUN not set}" "${QNX_USER:?QNX_USER not set}" "${QNX_PASS:?QNX_PASS not set}"
DEST="${DEST:-$HOME/qnx800}"

if [[ -f "$DEST/qnxsdp-env.sh" ]]; then
  echo "sdp: already installed at $DEST"
  exit 0
fi

echo "sdp: extracting QNX Software Center"
mkdir -p "$HOME/qnx"
sh "$QSC_RUN" --tar xf -C "$HOME/qnx"
CLT="$(find "$HOME/qnx" -name qnxsoftwarecenter_clt -type f | head -n 1)"
[[ -x "$CLT" ]] || { echo "sdp: qnxsoftwarecenter_clt not found after extraction" >&2; exit 1; }

auth=(-myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASS")
mask_key() { sed -E 's/[A-Z0-9]{4}(-[A-Z0-9]{4}){4}/<license key>/g'; }

if [[ -n "${QNX_KEY:-}" ]]; then
  echo "sdp: activating license key"
  "$CLT" "${auth[@]}" -addLicenseKey "$QNX_KEY" 2>&1 | mask_key
else
  # Documented alternative when only one license is deployed to the account
  # (the usual case for the free non-commercial license).
  echo "sdp: no license key given; syncing and activating the license deployed to this account"
  "$CLT" "${auth[@]}" -syncLicenseKeys -activateAll -listLicenseKeys 2>&1 | mask_key
fi

echo "sdp: installing SDP 8.0 to $DEST (large download; slow under emulation)"
"$CLT" "${auth[@]}" -cleanInstall -mirrorBaseline qnx800 -installBaseline com.qnx.qnx800 -destination "$DEST" 2>&1 | mask_key

# shellcheck disable=SC1091
source "$DEST/qnxsdp-env.sh"
qcc -V 2>&1 | head -n 3
command -v mkqnximage
echo "sdp: done"
