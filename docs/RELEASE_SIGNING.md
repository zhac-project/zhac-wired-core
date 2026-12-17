<!--
SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
SPDX-License-Identifier: AGPL-3.0-or-later
-->

# Signed releases

A hub installs an over-the-air update only if the image carries a signature from the project's release key. Someone
who takes over a GitHub release, or points a hub at a look-alike URL, cannot get firmware onto the hubs: they cannot
make a signature that fits.

This page is for the maintainer. It covers what is signed, the one-time setup, how a release is signed, how to
rotate the key, and what a hub does when a signature is missing or wrong.

Signing is active only when `main/release_keys.h` at the tag holds at least one key whose name is not `test`; until
then the release workflow publishes the release unsigned, with a warning, and neither the `release-signing`
environment nor the secret is used.

## What is signed, and what the hub checks

- The release workflow (`.github/workflows/release.yml`) signs every `-ota.bin` file: the app images the hub's
  Firmware page installs (`zhac-wired-s31-<tag>-ota.bin`, `zhac-wired-p4-rev1x-<tag>-ota.bin`,
  `zhac-wired-p4-rev3x-<tag>-ota.bin`). Each gets a file next to it named `<asset>.sig`: an ECDSA P-256
  signature over the SHA-256 of the whole image, exactly what `openssl dgst -sha256 -sign` writes.
- Not signed: the merged images, the bootloader, partition table and otadata parts, the C6 radio images and
  installers. They are written over USB or from the browser flasher, which need the board in front of you, and the
  hub never checks them.
- The hub, on an update (from the web UI, or started from elsewhere with an image URL):
  1. fetches `<image URL>.sig` first (at most 80 bytes, about 10 seconds, same redirect handling as the image; the
     clock is checked only between reads, so a slow server is still refused but may take a little longer);
  2. downloads the image into the spare slot;
  3. reads it back from flash, hashes it, and verifies the signature against the public keys compiled into the
     firmware (`main/release_keys.h`, one or two);
  4. only then switches the boot slot.
- The private key is never on a hub. The hub holds public keys only.

## One-time setup

You need `openssl` and a place to keep a private key offline (an encrypted disk or a hardware token), and admin
rights on the GitHub repository.

1. **Make two key pairs**, in a folder that is not a git checkout:

   ```sh
   sh /path/to/zhac-wired-core/tools/release-key.sh new release-1
   sh /path/to/zhac-wired-core/tools/release-key.sh new release-2
   ```

   Each call writes `release-N.pem` (the private key, mode 0600; it refuses to overwrite a file) and prints the
   public half as an entry for `main/release_keys.h`. Keep both printed entries. Run
   `release-key.sh point release-N.pem` to print an entry again. Nothing is uploaded anywhere.

   `release-1` signs the releases. `release-2` is the next key: it is only put into the firmware now, so a later
   rotation needs no emergency release.

2. **Keep `release-2.pem` offline** and put a backup of `release-1.pem` next to it. Neither goes into the repository
   (the `release-*.pem` pattern is git-ignored in case you run the script inside the checkout).

3. **Create the GitHub environment** `release-signing` (Settings, Environments, New environment):
   - Required reviewers: add at least one person who must approve each signing run. If you are the only
     maintainer, leave "Prevent self-review" off.
   - Deployment branches and tags: "Selected branches and tags", with the tag rule `v*`, so only a release tag can
     reach the key.
   - Environment secrets: add `ZHAC_RELEASE_KEY` with the full text of `release-1.pem`, including the
     `-----BEGIN PRIVATE KEY-----` and `-----END PRIVATE KEY-----` lines. Do not create a repository-level secret
     with this name: only the environment's reviewers should be able to release it to a run.

4. **Put the public keys into the firmware**, in one commit:
   - In `main/release_keys.h`, replace the `test` entry with the `release-1` and `release-2` entries the script
     printed (that order).
   - In `main/Kconfig.projbuild`, change `ZHAC_OTA_REQUIRE_SIGNATURE` from `default n` to `default y`, and drop the
     "Default n only until..." paragraph from its help text. Do both in the same commit: the `release` job fails
     when the option is `default y` but only the `test` key is compiled in, so a release cannot ask hubs for a
     signature that nothing signs.
   - Run `sh test/host/release_sig/run.sh` (it checks the key table is well formed), and build.
   - From the first tag with this commit on, every release must be signed: steps 1 to 3 have to be done before you
     tag it.

5. **Tag a release.** The `release` job builds and uploads everything to a draft release (visible only to people
   with write access); then the `sign` job waits for a reviewer. Open the run, check that the workflow file of the
   tag is the one you expect, and approve. The job signs each `-ota.bin`, checks every signature with the public
   key, uploads the `.sig` files, checks that every `-ota.bin` in the draft has one, and only then publishes the
   release. Until then the release does not exist for the Firmware page, the browser flasher or the "latest"
   link.

6. **Check it once by hand.** Download an `-ota.bin` and its `.sig` from the release, then:

   ```sh
   openssl pkey -in release-1.pem -pubout -out release-1.pub.pem
   openssl dgst -sha256 -verify release-1.pub.pem -signature <asset>.sig <asset>
   ```

   It prints `Verified OK`. Then update a test hub from its web UI.

Protection starts on a hub with the first release that has the keys built in. The hub that installs that release
is still running the old firmware, which does not check, so that one update goes in unchecked; every update after it
is checked.

Once a real key is in `release_keys.h`: if the secret is missing (step 3 not done, or a fork), or any signing step
fails, the `sign` job ends red (for a missing secret with the message "release not signed") and the release stays a
draft: nothing is published without its signatures. Fix the cause (add the secret, correct the key) and re-run the
failed `sign` job; it re-signs from the artifacts of the same run and publishes. A draft you no longer want can be
deleted on the Releases page.

Never use "Re-run all jobs" on a release run. It builds the images again, and they embed their build time, so the new
files differ from the ones already uploaded; the upload then overwrites the release assets, and the `.sig` files that
exist stop matching. Re-run only the failed job.

## Rotation

The hub holds one or two keys and accepts a signature from either. The check runs in the firmware that is
installed, not in the one being installed, so a key must be in the hubs before anything is signed with it.

Normal rotation, with `release-1` current and `release-2` next:

1. Keep releasing with `release-1`. Every hub that updates picks up `release-2` as a trusted key.
2. When the hubs you care about run a release that lists `release-2`, replace the environment secret
   `ZHAC_RELEASE_KEY` with the text of `release-2.pem`. Releases from now on are signed with `release-2`.
3. In the next release, replace the `release-1` entry in `release_keys.h` with a freshly generated `release-3`
   (offline, as in the setup). `release-2` is current, `release-3` is next. The table never holds more than two
   keys (`kReleaseKeyCount` is 1 or 2).

A hub that skipped the release that introduced a key cannot verify the new signatures. It has to be updated over USB
or with the browser flasher, which are not checked.

If the signing key leaks or is lost:
- Switch `ZHAC_RELEASE_KEY` to `release-2.pem` right away.
- Ship a release signed with `release-2` whose `release_keys.h` lists `release-2` and a new key, and no longer
  lists `release-1`. Until a hub installs it, that hub still trusts the old key.
- If both private keys are gone, hubs can no longer take an update over the network; they need USB or the browser
  flasher.

## When a signature is missing or wrong

The hub refuses the update, keeps running the current firmware, and shows one of these in the update dialog (the
`ota.complete` event's error text). The boot slot is never switched, and if the image was already in the spare
slot, its first block is erased so that not even the bootloader's fallback can start it:

| Message | Meaning |
| --- | --- |
| signature missing | the server answered 404 or 410 for `<image URL>.sig`. Nothing of the image was downloaded. |
| signature unreadable | the `.sig` is longer than 80 bytes, did not arrive in about 10 seconds (the clock is checked only between reads, so a slow server can take longer before it is refused), could not be fetched, or is not a P-256 DER signature |
| signature does not match a release key | the signature is well formed but none of the compiled-in keys verifies it for this image |
| signature check failed | the hub could not hash the image it wrote, or hit a read error or low memory while checking |

A signature that was valid for another image gives "does not match a release key": the signature covers one exact
file.

## Dev builds

A local build can skip the check: turn off "Install an update only with a valid release signature"
(`ZHAC_OTA_REQUIRE_SIGNATURE=n`) in `idf.py menuconfig`, under ZHAC. That hub installs unsigned images as before,
and logs that the signature was not checked. Never ship such a build: the release workflow builds with the
default.

Flashing over USB or from the browser flasher is not checked, whatever the setting, so a build with the check on
can always be replaced by a dev build that way.
