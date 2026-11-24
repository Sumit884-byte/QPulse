# x86_64 Ubuntu host for QNX SDP 8.0 (qcc, mkqnximage) on machines QNX doesn't
# support as hosts (e.g. Apple Silicon Macs). Docker runs it under emulation.
# The SDP itself lives in the `qnx-home` volume (mounted at /root), installed
# once by install-sdp.sh, so this image holds no QNX software or credentials.
#
# Approach adapted from github.com/DesignMaster-Solutions/qnx8-resmgr-codelab (Apache-2.0).
FROM --platform=linux/amd64 ubuntu:24.04
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
      ca-certificates tar gzip unzip file python3 make xxd cpio bc \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /work
