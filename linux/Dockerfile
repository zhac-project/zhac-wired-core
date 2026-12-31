# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# The Linux hub as an image. docker.sh builds the program and then this; README.md says how to run it.
# Nothing runs in the image while it is built, so a PC makes the ARM one without an emulator.
FROM debian:stable-slim
COPY zhacd /usr/local/bin/
# 20 is Debian's dialout, the group of a stick's port. The folder is here so that a new volume belongs to that user.
COPY --chown=1000:20 data /data
USER 1000:20
ENV ZHAC_HTTP_PORT=8080
EXPOSE 8080
VOLUME /data
ENTRYPOINT ["zhacd"]
CMD ["/data"]
