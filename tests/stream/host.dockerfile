# A Sunshine host with no screen, no sound card and no GPU, for tests/stream: a virtual X screen (Xvfb) showing a
# moving test picture, a null sound sink, and Sunshine's software encoders: x264, and MPEG-2 (mpeg2_mode = 2, as
# the console asks for it). Pinned to Sunshine's commit 738edb646494753fed1a4e4155389ae8e6e11fba, which has MPEG-2,
# so a test run is the same run tomorrow.
FROM lizardbyte/sunshine:738edb6-ubuntu-24.04
USER root
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends xvfb pulseaudio ffmpeg curl ca-certificates \
    && rm -rf /var/lib/apt/lists/*
COPY host-start.sh /usr/local/bin/host-start.sh
RUN chmod +x /usr/local/bin/host-start.sh
USER lizard
ENTRYPOINT ["/usr/local/bin/host-start.sh"]
