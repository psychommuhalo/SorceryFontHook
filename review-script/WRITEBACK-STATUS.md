# 写回验证

[反推映射用例](tests/reverse-mapping.test.mjs)核对整句编辑写回、嵌套子模板、重排与重复片段。[面板用例](tests/paratranz-review-ui-runtime.test.mjs)核对切页草稿、布局与确认提交。[安装脚本用例](tests/paratranz-review-bundle.test.mjs)使用本地样本核对安装产物。

从仓库根目录执行以下命令。

```powershell
py -3.11 -m unittest tests.test_paratranz_review_build_userscript
node --check review-script/userscript/sorcery-paratranz-review.user.js
node --test review-script/tests/*.test.mjs
```
