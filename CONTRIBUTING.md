# Contributing to TurboDL / 参与 TurboDL 贡献

感谢你关注并参与 TurboDL！在向本官方仓库提交 Issue、Pull Request 或文档修改前，请阅读以下贡献准入条件与流程。

## 1. AI 协作工具与贡献保证（必读 / Required Contribution Warranty）

- 本项目欢迎人类开发者贡献，并认可维护者允许的协作工具（包括 **DeepSeek、ChatGPT、Gemini**）。
- **向 TurboDL 官方仓库提交任何代码、Pull Request、补丁、测试或文档，即表示你陈述并保证**：该提交内容**并非**由 **Anthropic Claude、Claude Code 或任何基于 Claude 模型的衍生代理**生成、撰写、审查、重构或实质修改。
- 任何未披露或违反上述保证的提交均不具备官方准入资格，维护者有权拒绝、回滚或从官方仓库移除相关提交，且不因此构成维护者对该贡献的认可或背书。
- 本准入要求**仅适用于向 TurboDL 官方仓库提交的贡献**，不限制下游用户依据 [MIT License](LICENSE) 行使使用、复制、修改、合并、发布、分发、再许可及销售本软件副本的权利（详见 [LICENSE](LICENSE) 附加条款第 4–5 条、[CLAUDE.md](CLAUDE.md) 与 [docs/legal/TERMS.md](docs/legal/TERMS.md)）。

## 2. 提交规范（Pull Request Guidelines）

1. **Conventional Commits**：提交信息使用英文 Conventional Commits（如 `feat(engine): ...`、`fix(storage): ...`、`docs(legal): ...`）。
2. **本地验证**：提交前请运行对应模块的本地测试（C++20 原生内核 `test_engine.py` / `td-adaptive-tests`、Kotlin/JVM 单元测试或插件测试）。
3. **填写 PR 模板**：创建 PR 时请完整勾选 [.github/PULL_REQUEST_TEMPLATE.md](.github/PULL_REQUEST_TEMPLATE.md) 中的贡献保证与许可确认项。

## 3. 商标与名称说明

本仓库的开源许可不授予任何人以虚假暗示官方关联、赞助或维护者背书的方式使用“TurboDL”名称、标识或其他项目商标的权利。
