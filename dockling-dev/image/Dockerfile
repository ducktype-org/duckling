# Same release as CI and the self-hosted runners (ducktype-org/gh-runner-config), with the same
# versioned toolchain: GCC 15 and clang/LLVM 23.
FROM ubuntu:26.04

ENV DEBIAN_FRONTEND=noninteractive

# LLVM 23 is not in the Ubuntu 26.04 archive, so it comes from apt.llvm.org, as in CI.
RUN apt-get update -y && \
    apt-get install -y --no-install-recommends ca-certificates wget && \
    wget -qO /etc/apt/trusted.gpg.d/apt.llvm.org.asc https://apt.llvm.org/llvm-snapshot.gpg.key && \
    echo "deb https://apt.llvm.org/resolute/ llvm-toolchain-resolute-23 main" > /etc/apt/sources.list.d/llvm-23.list

RUN apt-get update -y && \
    apt-get install -y --no-install-recommends \
    # Basic tools
    ca-certificates \
    bash-completion \
    curl \
    git \
    wget \
    xz-utils \
    make \
    pkg-config \
    ssh \
    gh \
    less \
    # Python
    python3 \
    python3-pip \
    python3-dev \
    python3-venv \
    python3-click \
    python3-yaml \
    python3-requests \
    # g++ & clang
    gcc-15 \
    g++-15 \
    clang-23 \
    clang++-23 \
    clang-tools-23 \
    clang-format-23 \
    clang-tidy-23 \
    clangd-23 \
    # Linker used by gh runners
    mold \
    # Build tools
    cmake \
    ninja-build \
    # Embeds LLVM bitcode into duckc sources
    xxd \
    # LLVM
    llvm-23 \
    llvm-23-dev \
    libclang-23-dev \
    llvm-23-runtime \
    # Docs deps
    doxygen \
    graphviz \
    libgraphviz-dev \
    # Coverage deps: genhtml, and the profile runtime of -fprofile-instr-generate
    lcov \
    libclang-rt-23-dev \
    # Python formatter (format_repo_py.sh)
    black \
    # Builds the Duckling VS Code extension (dockling-dev/vscode-extension.sh); node 22 as in
    # the duckling_ls_publish workflow
    nodejs \
    npm \
    # Libraries
    libzstd-dev \
    zlib1g-dev \
    # Additional
    jq \
    build-essential \
    libssl-dev \
    libffi-dev \
    libicu78 \
    # System ICU; without it the build compiles ICU itself (dev/dependencies/ICU.cmake), as CI does
    libicu-dev \
    valgrind \
    libsqlite3-dev \
    libgfortran5 \
    software-properties-common \
    rsync \
    nlohmann-json3-dev \
    nano \
    gdb \
    # Profiling & diagnostics. linux-perf is a real /usr/bin/perf that runs on any host kernel.
    linux-perf \
    heaptrack \
    strace \
    htop \
    && \
    # Make g++-15 default
    update-alternatives --install /usr/bin/gcc gcc /usr/bin/gcc-15 100 && \
    update-alternatives --install /usr/bin/g++ g++ /usr/bin/g++-15 100 && \
    apt-get clean && \
    rm -rf /var/lib/apt/lists/*

# install rust
ENV RUSTUP_HOME=/var/rustup
# Only the toolchain dev/rust-toolchain.toml pins, the one CI's clippy and rustfmt run, so cargo
# under dev/ needs no download. Keep in sync with that file. Do NOT set RUSTUP_TOOLCHAIN: it
# overrides the toolchain file, so cargo would no longer use CI's version.
# The installer is saved to a file first, so a failed download fails the attempt (`curl | sh` would
# run an empty script and succeed). rustup's own TLS client also fails intermittently here
# ("received corrupt message of type InvalidContentType"), so the whole step retries.
ARG DUCK_RUST_TOOLCHAIN=1.90.0
RUN for attempt in 1 2 3 4 5; do \
        curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs -o /tmp/rustup-init.sh && \
        sh /tmp/rustup-init.sh -y --no-modify-path --profile default \
            --default-toolchain "$DUCK_RUST_TOOLCHAIN" \
            --component clippy,rustfmt,rust-src,rust-analyzer && \
        rm /tmp/rustup-init.sh && exit 0; \
        sleep 5; \
    done; exit 1
# World-writable, so a bumped toolchain file auto-installs whichever user the container runs as.
ENV RUSTUP_AUTO_INSTALL=1
RUN chmod -R a+rwX /var/rustup
RUN chmod o+rx /root
RUN chmod -R o+r /root/.cargo

RUN echo 'source /usr/share/bash-completion/bash_completion' >> /etc/bash.bashrc
COPY bash_completion/* /etc/bash_completion.d/
COPY bin/* /bin/

# RUN echo 'PS1="\[\e[1;32m\]\u@\h\[\e[0m\]:\[\e[1;34m\]\w\[\e[0m\]\$ "' >> /etc/bash.bashrc
# RUN echo 'PS1="\[\e[1;92m\]\$(git branch --show-current 2>/dev/null)\[\e[0m\] \[\e[1;34m\]\w\[\e[0m\] \$ "' >> /etc/bash.bashrc
RUN echo 'PS1="\[\e[1;92m\]\$(sed '\''s/ref: refs\/heads\///'\'' /duckling/.git/HEAD 2>/dev/null)\[\e[0m\] \[\e[1;34m\]\w\[\e[0m\] \$ "' >> /etc/bash.bashrc
RUN echo 'alias grep="grep --color=auto"' >> /etc/bash.bashrc
RUN echo 'alias ls="ls --color=auto"' >> /etc/bash.bashrc

SHELL ["/bin/bash", "-c"]
WORKDIR /duckling

ENV LLVM_DIR=/usr/lib/llvm-23
ENV PATH=/home/ubuntu/.local/bin:/root/.cargo/bin:/usr/lib/llvm-23/bin:$PATH
ENV HOME=/home/ubuntu
# The only UTF-8 locale the image has. VS Code's terminal sets LANG=en_US.UTF-8 when LANG is unset,
# and every shell then warns that it cannot change to that locale.
ENV LANG=C.UTF-8

# ssh reads keys from the passwd home (/root for root), not from $HOME, so point root at the
# mounted /home/ubuntu/.ssh as well. Under rootless docker the container runs as root
# (`run.sh`, the rootless devcontainer) whatever DEFAULT_USER the image was built with.
RUN rm -rf /root/.ssh && ln -s /home/ubuntu/.ssh /root/.ssh

ARG UID=1000
ARG GID
ARG DEFAULT_USER=ubuntu

# `groupmod` can fail with exit code 4 when the provided GID is already in use in the container.
# Our only concern is that the GID of created files match the GID of the user outside the container,
# so we can use the already existing group with this GID instead of ubuntu group.
# This is the case for macOS users whose GID is usually 20 (`staff`).
RUN echo gid ${GID} uid ${UID} expr ${GID:-${UID}}       && \
    ( groupmod -g ${GID:-${UID}} ubuntu || [ $? == 4 ] ) && \
    usermod -u ${UID} -g ${GID:-${UID}} ubuntu

USER ${DEFAULT_USER}

CMD ["/bin/bash"]
