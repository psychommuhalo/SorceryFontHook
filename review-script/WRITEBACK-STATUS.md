# 写回验证

[结构化编辑用例](tests/structured-edit.test.mjs)核对换序、嵌套子模板、空分支和词条 ID。[面板用例](tests/paratranz-review-ui-runtime.test.mjs)核对切页草稿与部分失败后的重试。[安装脚本用例](tests/paratranz-review-bundle.test.mjs)使用本地样本核对变更清单和原始行。

从仓库根目录执行以下命令。

```powershell
py -3.11 -m unittest tests.test_paratranz_review_build_userscript
node --check review-script/userscript/sorcery-paratranz-review.user.js
node --test review-script/tests/*.test.mjs
```
