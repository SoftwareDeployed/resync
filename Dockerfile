FROM debian:13-slim
COPY --from=node:24-bookworm-slim /usr/local/bin/node /usr/local/bin/node

ENV DEBIAN_FRONTEND=noninteractive \
    OPAMROOT=/home/opam/.opam

RUN apt-get update && apt-get install -y --no-install-recommends \
    bash \
    build-essential \
    bubblewrap \
    ca-certificates \
    curl \
    git \
    libev-dev \
    libffi-dev \
    libgmp-dev \
    libicu-dev \
    libpq-dev \
    m4 \
    opam \
    patch \
    pkg-config \
    rsync \
    unzip \
    && rm -rf /var/lib/apt/lists/*

  ARG WATCHEXEC_VERSION=2.8.0
  RUN curl -fsSL "https://github.com/watchexec/watchexec/releases/download/v${WATCHEXEC_VERSION}/watchexec-${WATCHEXEC_VERSION}-x86_64-unknown-linux-musl.tar.xz" -o /tmp/watchexec.tar.xz \
      && tar -xJf /tmp/watchexec.tar.xz -C /usr/local/bin --strip-components=1 \
      && rm /tmp/watchexec.tar.xz

# Standalone pnpm, matching packageManager and the Linux x64 build target.
ARG PNPM_VERSION=12.29.0
RUN curl -fsSL "https://registry.npmjs.org/@pnpm/exe.linux-x64/-/exe.linux-x64-${PNPM_VERSION}.tgz" -o /tmp/pnpm.tgz \
    && echo "55813b04f78ed8baf7ab572cf998ab7707399a1a64cf53accb231455108d05e9  /tmp/pnpm.tgz" | sha256sum -c - \
    && tar -xzf /tmp/pnpm.tgz -C /usr/local/bin --strip-components=1 package/pnpm \
    && rm /tmp/pnpm.tgz && test "$(pnpm --version)" = "$PNPM_VERSION"

RUN useradd --create-home --shell /bin/bash opam

USER opam
WORKDIR /workspace
SHELL ["/bin/bash", "-lc"]

RUN opam init --bare --disable-sandboxing --yes
