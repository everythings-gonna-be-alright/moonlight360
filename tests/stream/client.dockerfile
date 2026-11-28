# The console's stand-in for tests/stream: an ordinary Linux machine that builds the app's stream code with
# tests/pc in place of the console's SDK, and runs it against the test host.
FROM debian:trixie
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends build-essential cmake ninja-build pkg-config \
    libcurl4-openssl-dev zlib1g-dev python3 curl ca-certificates git && rm -rf /var/lib/apt/lists/*
