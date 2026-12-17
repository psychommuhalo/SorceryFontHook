# ParaTranz 校对与辅助翻译

在 Chrome 或 Edge 的 Tampermonkey 中安装[校对脚本](userscript/sorcery-paratranz-review.user.js)，只启用一份。登录 ParaTranz 项目，打开字符串页并选中词条，在右侧打开「Sorcery校对」。

面板按当前文件和行定位完整句。流程图高亮选中词条及所属分支。需要读取权限时，在设置中填写 ParaTranz API Token。

固定文字和槽位顺序保存在模板行。拖动槽位或用按钮换序，分支译文在各自输入框编辑。点击保存时，脚本用当前登录账号逐条提交变动的译文。

[写回验证](WRITEBACK-STATUS.md)记录离线检查入口。
