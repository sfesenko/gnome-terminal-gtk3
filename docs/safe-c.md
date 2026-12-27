Safe C / Safe C++ checks
========================

The `safe-c` CI job runs [Safe C / Safe C++](https://github.com/safe-c-project/safe-c)
over `_build/compile_commands.json` and uploads `safe-c-report.txt`. It is
advisory: findings exit 0, setup/build/analyzer errors fail the job. Generated
sources and external headers are excluded; findings are deduplicated and capped
per file.

Reproduce locally (v0.5.31):

```
curl -fsSL -o safe-c.tar.gz \
  https://github.com/safe-c-project/safe-c/releases/download/safe-c-v0.5.31/safe-c-linux-x86_64.tar.gz
mkdir -p safe-c && tar -xzf safe-c.tar.gz -C safe-c
export PATH="$PWD/safe-c/safe-c-linux-x86_64/bin:$PATH"
meson setup _build && ninja -C _build
python3 .github/scripts/safe-c-check.py _build/compile_commands.json | tee safe-c-report.txt
```
