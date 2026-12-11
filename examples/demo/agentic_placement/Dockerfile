# The agentic placement demo's container: Ubuntu 24.04 with what building
# Layout Engine extensions against its prebuilt SDK needs (GCC 13, cmake,
# SWIG, Tcl and readline), Claude Code, and the libraries le_shell's window
# needs to draw on the host's display (WSLg or X11; Mesa's software GL is
# enough, since Layout Engine renders on the CPU). `le` itself isn't
# installed: the demo installs it with pip. See README.md.
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake swig tcl-dev libreadline-dev libgl-dev ccache \
    python3 python3-venv git openssh-client ca-certificates curl less nano \
    libx11-6 libxrandr2 libxinerama1 libxcursor1 libxi6 libxext6 libgl1 libopengl0 libglx-mesa0 libgl1-mesa-dri \
 && rm -rf /var/lib/apt/lists/*

# A user with the host user's id, so files in the bind-mounted work
# directory stay the host user's.
ARG UID=1000
RUN userdel -r ubuntu 2>/dev/null; useradd -m -u ${UID} -s /bin/bash demo
USER demo
WORKDIR /home/demo

# pip installs into a virtual environment (Ubuntu's own Python is
# externally managed), first on PATH, so `pip install` and `le` just work.
# run.sh mounts named volumes on ~/.claude and ~/.layout_engine: a new volume
# takes its mount point's owner from the image, and one mounted where the
# image has no directory is root's, which demo can't write.
RUN mkdir -p /home/demo/.claude /home/demo/.layout_engine \
 && python3 -m venv /home/demo/.venv \
 && curl -fsSL https://claude.ai/install.sh | bash
ENV PATH="/home/demo/.venv/bin:/home/demo/.local/bin:${PATH}" \
    CLAUDE_CONFIG_DIR=/home/demo/.claude
WORKDIR /home/demo/work
CMD ["bash", "-l"]
