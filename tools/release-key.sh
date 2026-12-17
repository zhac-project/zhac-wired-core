#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# The release key pair of signed hub updates (R3). Local only: nothing is sent anywhere.
#
#   tools/release-key.sh new <name>        make a P-256 key pair: <name>.pem (the PRIVATE key, mode 0600, never
#                                          overwritten) and print its public half as the main/release_keys.h entry
#   tools/release-key.sh point <name>.pem  print that entry again (the release workflow does not run this script: it
#                                          derives the point with openssl inline, no repo script next to the key)
#
# The entry goes to stdout (paste it into main/release_keys.h), the reminders to stderr. The key is named after the
# file ("release-1.pem" -> "release-1"). docs/RELEASE_SIGNING.md has the whole procedure.
set -eu
umask 077

die() { echo "release-key.sh: $*" >&2; exit 1; }
usage() { echo "usage: $0 new <name> | point <key.pem>" >&2; exit 2; }

# The public key of a P-256 PEM ($1) as a release_keys.h entry named $2: the 65-byte point 0x04|X|Y, 12 bytes to a
# line. A SubjectPublicKeyInfo of a P-256 key is this fixed 26-byte prefix plus the point, 91 bytes in all: any other
# curve or key type has another prefix or length and is refused here, not at the hub.
entry() {
    case $2 in *[!A-Za-z0-9._-]* | '') die "the key name may use only letters, digits, . _ - ($2)" ;; esac
    spki=$(openssl pkey -in "$1" -pubout -outform DER | od -An -v -tx1 | tr -d ' \n')
    pt=${spki#3059301306072a8648ce3d020106082a8648ce3d030107034200}
    [ "$pt" != "$spki" ] && [ ${#pt} -eq 130 ] && [ "${pt%${pt#??}}" = 04 ] || die "$1 is not a readable P-256 key"
    printf '    {"%s",\n     {\n' "$2"
    printf '%s' "$pt" | awk '{ for (i = 1; i < length($0); i += 2) {
                                   printf "%s0x%s,", (n % 12 ? " " : (n ? "\n        " : "        ")), substr($0, i, 2); n++ }
                               print "" }'
    printf '     }},\n'
}

case ${1:-} in
    new)
        [ $# -eq 2 ] || usage
        pem=$2.pem
        [ ! -e "$pem" ] && [ ! -h "$pem" ] || die "$pem already exists; not overwriting it"
        # Into a private temp file first: a file somebody else made meanwhile is never replaced or deleted.
        tmp=$(mktemp "$pem.XXXXXX")
        trap 'rm -f "$tmp"' EXIT
        openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$tmp"
        chmod 600 "$tmp"
        out=$(entry "$tmp" "$(basename "$2")") || exit 1
        mv -n "$tmp" "$pem" 2>/dev/null || :
        [ ! -e "$tmp" ] || die "$pem appeared meanwhile; nothing written"
        printf '%s\n' "$out"
        {
            echo "wrote $pem (mode 0600): the PRIVATE key."
            echo "Store the private key offline; put it in the GitHub environment secret ZHAC_RELEASE_KEY"
            echo "(only the key that signs the releases; the next key stays offline). Only the entry above"
            echo "goes into main/release_keys.h."
        } >&2
        ;;
    point)
        [ $# -eq 2 ] || usage
        [ -f "$2" ] || die "$2: no such file"
        entry "$2" "$(basename "$2" .pem)"
        ;;
    *) usage ;;
esac
