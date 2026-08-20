"""Windows nativeテストへPlatformIO同梱MinGWと静的runtimeを設定する。

正常系ではtoolchain-gccmingw32のbinをPATH先頭へ追加する。
package未導入時はPATHを変更せず、PlatformIO本体の依存解決エラーを保持する。
"""

from os.path import join

# PlatformIO/SConsが提供するビルド環境を取得。
Import("env")

# Windows native環境へ固定版GCCを割り当て、端末ごとのcompiler差をなくす。
toolchain_dir = env.PioPlatform().get_package_dir("toolchain-gccmingw32")
if toolchain_dir:
    env.PrependENVPath("PATH", join(toolchain_dir, "bin"))

# 生成したテスト実行ファイル単体でGCC runtimeを解決できるよう静的linkする。
env.Append(LINKFLAGS=["-static-libgcc", "-static-libstdc++"])
