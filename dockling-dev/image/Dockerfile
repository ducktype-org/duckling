FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

# LLVM 23 is not in the Ubuntu 24.04 archive, so it comes from apt.llvm.org, as in CI.
# GCC 15 is not in it either, so it comes from the ubuntu-toolchain-r/test PPA.
RUN apt-get update -y && \
    apt-get install -y --no-install-recommends ca-certificates wget && \
    wget -qO /etc/apt/trusted.gpg.d/apt.llvm.org.asc https://apt.llvm.org/llvm-snapshot.gpg.key && \
    echo "deb https://apt.llvm.org/noble/ llvm-toolchain-noble-23 main" > /etc/apt/sources.list.d/llvm-23.list && \
    wget -qO /etc/apt/trusted.gpg.d/ubuntu-toolchain-r.asc \
        "https://keyserver.ubuntu.com/pks/lookup?op=get&search=0xC8EC952E2A0E1FBDC5090F6A2C277A0A352154E5" && \
    echo "deb https://ppa.launchpadcontent.net/ubuntu-toolchain-r/test/ubuntu noble main" \
        > /etc/apt/sources.list.d/ubuntu-toolchain-r.list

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
    g++-15 \
    clang-23 \
    clang++-23 \
    clang-format-23 \
    clang-tidy-23 \
    clangd-23 \
    # Linker used by gh runners
    mold \
    # Build tools
    cmake \
    ninja-build \
    # LLVM
    llvm-23 \
    llvm-23-dev \
    libclang-23-dev \
    llvm-23-runtime \
    # Docs deps
    doxygen \
    graphviz \
    libgraphviz-dev \
    # Coverage deps
    lcov \
    # Libraries
    libzstd-dev \
    zlib1g-dev \
    # Additional
    jq \
    build-essential \
    libssl-dev \
    libffi-dev \
    libicu74 \
    valgrind \
    libsqlite3-dev \
    libgfortran5 \
    software-properties-common \
    rsync \
    nlohmann-json3-dev \
    nano \
    gdb \
    && \
    # Make g++-15 default
    update-alternatives --install /usr/bin/gcc gcc /usr/bin/gcc-15 100 && \
    update-alternatives --install /usr/bin/g++ g++ /usr/bin/g++-15 100 && \
    apt-get clean && \
    rm -rf /var/lib/apt/lists/*

# install rust
ENV RUSTUP_HOME=/var/rustup
ENV RUSTUP_TOOLCHAIN=stable
ENV RUSTUP_AUTO_INSTALL=1
RUN curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y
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

RUN if [ "$DEFAULT_USER" = "root" ]; then \
        rm -rf /root/.ssh && ln -s /home/ubuntu/.ssh /root/.ssh; \
    fi

USER ${DEFAULT_USER}

CMD ["/bin/bash"]
