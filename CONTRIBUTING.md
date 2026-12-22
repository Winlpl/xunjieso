# 参与贡献 / Contributing

感谢你愿意改进迅捷搜引擎！Thanks for helping improve xunjieso.

## 交流与反馈 / Where to start

- **使用问题、集成讨论与想法**：优先到 [Discussions](https://github.com/Winlpl/xunjieso/discussions) 交流；更多入口见 [SUPPORT.md](SUPPORT.md)。
- **可复现的 Bug**：使用 [Issue 模板](https://github.com/Winlpl/xunjieso/issues/new/choose) 提交，附上系统版本、引擎版本、查询模式和复现步骤。
- **安全漏洞**：请按 [SECURITY.md](SECURITY.md) 私密报告，不要公开提交 Issue。
- **较大的功能或接口改动**：建议先开 Discussion 或 Issue 对齐方向，再提交 Pull Request。

参与本项目（包括 Issues、Discussions、Pull Requests）即表示同意遵守 [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md)。

## 开发与构建 / Development and build

需要 CMake 3.24+、C++20 编译器；Windows 使用 MSVC，Linux / macOS 使用 GCC 或 Clang。Lua 5.4.7 与已抽取的 libpg_query 源码随仓库放在 `依赖/` 下；oneTBB / PCRE2 在 Linux、macOS 用系统包（`libtbb-dev libpcre2-dev` / `brew install tbb pcre2`），Windows 的预编译 `.lib` 不入库，需本机自备或按 `.github/workflows/ci.yml` 从官方源码构建。Linux / macOS 构建 libpg_query 不联网（仓库自带已抽取源码）。

```bash
cmake --preset windows-x64
cmake --build build/windows-x64 --config Release

cmake --preset linux-x64
cmake --build build/linux-x64

cmake --preset macos-arm64
cmake --build build/macos-arm64
```

运行测试（详见 [README](README.md#构建)）：

```bash
ctest --test-dir build/windows-x64 -C Release --output-on-failure
ctest --test-dir build/linux-x64 --output-on-failure
```

## 提交 Pull Request / Pull requests

- 保持改动聚焦，一个 PR 尽量只解决一个问题，避免混入无关的格式调整。
- 保持公共 C ABI 兼容：非必要不修改 `xunjieso.h` 中已有函数签名、结构体布局与导出名；确需变更时请说明原因和迁移方式。
- 修改索引格式、查询语义或 SQL / Lua 行为时，请同步更新 README、`xunjieso.h` 注释或相关文档，并补充或更新测试。
- 涉及构建的改动请在本机完成编译验证，并在 PR 中说明验证平台与结果。
- 代码风格尽量与现有代码保持一致（C++20；业务代码中的中文标识符是项目既有风格，请沿用）。
- 提交 PR 时请按 [PR 模板](.github/PULL_REQUEST_TEMPLATE.md) 填写改动说明与验证结果。

## 许可证 / License

提交贡献即表示你同意以本项目的 [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE) 发布你的改动。