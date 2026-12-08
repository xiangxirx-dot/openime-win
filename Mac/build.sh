#!/usr/bin/env bash
# macOS 构建脚本：brew install librime && ./Mac/build.sh
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"

cmake -S "$here" -B "$root/mac-build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$root/mac-build" --parallel

echo
echo "自测："
OPENIME_RIME_DATA="$root/resources/rime/runtime/rime-data" \
OPENIME_RIME_USER="$HOME/Library/Application Support/OpenIME/Rime" \
  "$root/mac-build/openime-cli" --dump nihao | head -5

echo
echo "装输入法（要重启登录或注销后生效）："
echo "  cp -R $root/mac-build/pkg/OpenIME.app ~/Library/Input\\ Methods/"
echo "  系统设置 → 键盘 → 输入法 → 编辑 → + → 简体中文 → OpenIME"
