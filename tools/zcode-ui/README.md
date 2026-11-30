# ZCode「连接硬件」设置页

在 ZCode 桌面版的设置侧栏里加一个 **连接硬件** 入口（位置：基础设置组，
「键盘快捷键」之后、「Agent 能力」之前），点开是一页桥接/设备状态，以及
启停桥接、装钩子、刷写、打包这些可以直接点的动作。

## 为什么用这种方式

ZCode 的插件清单（`.zcode-plugin/plugin.json`）只支持 `skills` / `commands` /
`hooks` / `mcpServers`，**没有设置页这类 UI 贡献点**；侧栏本身是编译进
`app.asar` 的 React 代码。所以这里直接改安装目录：

1. 把 [`inject.js`](inject.js) 内联进 `out/renderer/index.html`；
2. `index.html` 变长 N 字节，它后面的文件数据整体后移 N；
3. asar header 里同步改 `size` / `offset` / `integrity` 哈希——数字和哈希的
   字符数保持不变，所以 header JSON 长度不变，asar 结构仍然合法。

只改写 header（约 7.3MB）和 `index.html` 之后的尾部（约 3MB），备份约 10MB。
实测搬移后所有尾部文件哈希不变，补丁版也能正常启动。

## 用法

```bash
python tools/zcode-ui/patch.py check    # 当前是原始态还是已打补丁
python tools/zcode-ui/patch.py apply    # 打补丁（ZCode 可以开着）
python tools/zcode-ui/patch.py revert   # 回滚
```

改完 **重启 ZCode** 生效。默认目标 `D:\ZCODE\resources\app.asar`，可用
`--asar` 指到别的安装路径。

ZCode 升级会整体替换 `app.asar`，补丁随之消失；重跑 `apply` 即可。升级后
旧备份对不上新文件，`revert` 会拒绝执行（`--force` 可强行覆盖，通常不需要，
直接删掉 `.backup/` 也行）。

如果打完补丁 ZCode 起不来：关掉 ZCode，在资源管理器里运行
`python tools/zcode-ui/patch.py revert`，或把 `.backup/header.bin` 和
`.backup/tail.bin` 按 `meta.json` 的位置写回去。

## 页面内容

- **桥接服务**：是否在跑、运行时长，以及 启动 / 停止 / 重启 按钮。
- **设备**：最近轮询的 IP 和心跳时间。
- **维护动作**：安装 ZCode 钩子、刷写固件、打发布包，点「运行」直接执行；
  「刷写」需要再点一次确认。每行仍保留「复制」。
- **任务输出**：最近一次动作的退出码和最后十几行日志。

## 控制服务

页面在 `file://` 源里起不了进程，所有按钮都发给
[`tools/hardware-hub.py`](../hardware-hub.py)（只绑 `127.0.0.1:8786`）：

| 接口 | 作用 |
| --- | --- |
| `GET /state` | 桥接状态 + 当前任务 + 日志尾巴 |
| `POST /bridge/start\|stop\|restart` | 启停 `bridge.py`（作为子进程） |
| `POST /job {"action":"hooks\|flash\|release"}` | 跑 install-hooks / flash / make-release |

写接口要求 `Origin: null`（或没有 Origin）+ `X-ZCode-HW: 1` +
`Content-Type: application/json`，普通网页的表单 POST 和 no-cors 请求过不了。

开机启动由启动目录里的 `ZCode hardware hub.lnk`（指向
[`tools/hardware-hub.vbs`](../hardware-hub.vbs)）拉起；hub 再拉起桥接。
原来的快捷方式指向 `bridge-hidden.vbs`，想恢复「不经 hub 直接起桥接」，
把快捷方式改回去即可（但页面上的启停按钮就会变成不可用）。

`/status` 与 `/health` 是仅有的两个带 `Access-Control-Allow-Origin: *` 的
桥接接口（设置页是 `file://` 源），返回内容不含用量数据。

## 实现说明

`inject.js` 克隆侧栏里已有的导航按钮来保证样式一致，用
`MutationObserver` 在侧栏重渲染后补回节点；面板覆盖在
`[data-settings-content-frame]` 上，点其它设置项或按 Esc 关闭。不改 React 树。
重新 `apply` 时会先剥掉上一次注入的整段，所以可以反复更新 `inject.js`。

`.backup/` 是补丁备份（约 10MB），已被 `.gitignore` 排除。

## 调试技巧

想不重启当前 ZCode 就验证注入脚本，可以起一个隔离的探针实例（独立
userData，不影响正在用的数据）：

```bash
ZCODE_DESKTOP_USE_ELECTRON_DEFAULT_USER_DATA=1 \
ZCODE_DESKTOP_HOME_DIR=/tmp/probe/home \
"D:/ZCODE/ZCode.exe" --user-data-dir=/tmp/probe/userdata --remote-debugging-port=9333
```

然后通过 CDP（`http://127.0.0.1:9333/json/list`）点设置、注入脚本、截图。
默认安装会走固定 userData，不加 `ZCODE_DESKTOP_USE_ELECTRON_DEFAULT_USER_DATA=1`
会被单实例锁挡掉。
