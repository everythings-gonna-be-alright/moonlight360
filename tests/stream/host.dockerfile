# A Sunshine host with no screen, no sound card and no GPU, for tests/stream: a virtual X screen (Xvfb) showing a
# moving test picture, a null sound sink, and Sunshine's software (x264) encoder. Pinned, so a test run is the same
# run tomorrow. Upstream Sunshine has no MPEG-2: these tests stream H.264.
FROM lizardbyte/sunshine:v2026.1128.53041-ubuntu-24.04
USER root
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends xvfb pulseaudio ffmpeg curl ca-certificates \
    && rm -rf /var/lib/apt/lists/*
COPY host-start.sh /usr/local/bin/host-start.sh
RUN chmod +x /usr/local/bin/host-start.sh
USER lizard
ENTRYPOINT ["/usr/local/bin/host-start.sh"]
