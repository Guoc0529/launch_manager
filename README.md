# launch_manager

ROS 一键启停 / 多 launch 统一管理的包，附带一个 Python supervisor（推荐使用）和
一个已废弃的 C++ 服务端。

仓库只装这一个 ROS 包（`launch_manager`），不依赖其它业务包。

## 它能干什么

- 用一份 YAML 配置文件描述所有需要托管的 launch / 节点；
- 一个 **supervisor 节点** 常驻在 roscore 上，提供 `/onekey/toggle` 服务；
- 调用 `toggle` → 先**全部停止** → 等待 → 再**全部启动**；
- 每个节点可选两种运行模式：
  - `headless` — 后台跑，日志写到 `logs/<name>.log`；
  - `headed`  — **弹一个独立的 gnome-terminal 窗口**（自带关窗），方便人工看日志 / Ctrl-C。

## 目录结构

```
launch_manager/
├── package.xml
├── CMakeLists.txt
├── README.md
├── config/
│   ├── nodes.yaml             # ⭐ supervisor 主用的配置文件 (按节点声明 cmd/workdir/mode)
│   └── launch_config.yaml     # 旧版 C++ 服务端用的 yaml, 已废弃, 仅留作参考
├── launch/
│   ├── onekey_supervisor.launch  # ⭐ 启动 supervisor 的入口
│   └── manager.launch            # 旧版 C++ 服务端入口, 已废弃
├── scripts/
│   ├── onekey_supervisor.py      # ⭐ 主程序 (Python)
│   ├── auto_fill_node_names.py   # 辅助工具: 自动填 nodes.yaml 里的 node_name
│   └── launch_control_client.py  # 旧版 C++ 客户端, 已废弃
├── sh/
│   └── start_sh.sh               # headed 模式下的终端启动 + 自动关窗脚本
├── src/
│   └── launch_manager_node.cpp   # 旧版 C++ 服务端, 已废弃
└── srv/
    └── LaunchControl.srv         # 旧版服务定义, 已废弃
```

> 加 ⭐ 的是当前真正在用的文件；其余是早期 C++ 版本，已不再维护，留作历史参考。

## 1. 准备工作：修改 `config/nodes.yaml`

仓库里的 `config/nodes.yaml` 是示例配置，每条 `toggle` 项含义：

| 字段 | 含义 |
|---|---|
| `name` | 显示名，仅用于日志/标题 |
| `cmd` | 真正执行的 shell 命令串（通常 `source setup.bash && roslaunch ...`） |
| `workdir` | `cmd` 执行前 `cd` 到的目录 |
| `stop_keyword` | 关停时 `pkill -9 -f` 用的关键字（命中后 headed 终端会**自动销毁**） |
| `node_name` | ROS 节点名（用于 `rosnode kill`，留空或 `TODO_FILL` 表示不主动 kill） |
| `mode` | `headless`（默认）/ `headed`（弹窗）。不填则用全局 `mode` 字段 |
| `delay` | 启动后等待多少秒再启下一条 |

把 `workdir`、`cmd` 改成你**自己环境**下的路径即可；ROS 节点名那一列
`TODO_FILL` 可以用 `scripts/auto_fill_node_names.py --apply` 自动回填。

`config/nodes.yaml` 顶部还有两个段：
- `mode` — 全局默认模式（`headless` / `headed`）
- `always_on` — 永远在线组（supervisor 不会去 kill，仅作注释/参考）

## 2. 启动 launch（启动 supervisor）

supervisor 本身就是一个 launch 文件：

```bash
# 1) 让 ROS 找到这个包
source ~/your_ws/devel/setup.bash    # 你 onekey_start 工作空间的 setup.bash

# 2) 启动 supervisor
roslaunch launch_manager onekey_supervisor.launch

# 想指定 yaml:
roslaunch launch_manager onekey_supervisor.launch config:=/abs/path/to/nodes.yaml

# 想强制全部 headed (弹窗):
roslaunch launch_manager onekey_supervisor.launch mode:=headed
```

launch 时 supervisor 会：
1. 读 `config/nodes.yaml`；
2. **立刻**把所有 `toggle` 项按顺序启动一遍（headless 写日志 / headed 弹窗）；
3. 在 roscore 上注册 `/onekey/toggle` 服务。

### 启动一个 launch 节点时实际发生什么

#### headless 模式（默认）

```text
supervisor
  └─ bash -lc "<cmd>"
       └─ roslaunch / 你 cmd 里的任何进程
   日志 → /home/wh/shantui/onekey_start/logs/<name>.log
   杀法 : kill 整个进程组 (process group), SIGTERM
```

后台静默跑，无窗口，日志全在文件里。

#### headed 模式（弹窗）

```text
supervisor
  └─ gnome-terminal --window --title="onekey/<name>" -- sh/start_sh.sh <workdir> "<cmd>"
       └─ sh/start_sh.sh
            └─ cd <workdir>
            └─ exec bash -c "<cmd>"   ← 这里就是你 cmd 里 source setup.bash && roslaunch ...
```

每个 headed 节点会**单独开一个 gnome-terminal 窗口**，标题是 `onekey/<name>`。
节点进程死了，`sh/start_sh.sh` 的 `exec` 会让窗口**瞬间自动销毁**，不会留死窗口。

## 3. 关闭 launch（重启全部节点）

```bash
# 一次性: stop-all → 等 5 秒 → start-all
rosservice call /onekey/toggle
```

执行流程：
1. **阶段 1** — 对所有填了 `node_name` 的项发 `rosnode kill`，给节点 2 秒退；
2. **阶段 2** — headed 项用 `pkill -9 -f <stop_keyword>` 强杀对应的 roslaunch；
   强杀后 `start_sh.sh` 的 `exec` 会让对应终端窗口**自动销毁**；
3. **阶段 3** — `rosnode cleanup` 清掉 roscore 上的僵尸注册；
4. headless 项按 process group SIGTERM；
5. 等待 5 秒；
6. 重新走一遍 §2 的启动流程。

## 4. 单独停止 / 启动某个节点

supervisor 不直接提供单节点 API。最简单的办法：

- 只想重启一项：直接编辑 `nodes.yaml`，把对应项临时挪走 / 注释，`rosservice call /onekey/toggle`；
- 或者直接用 `pkill -9 -f <stop_keyword>` + 自己手动在 workdir 里跑一次 cmd。

## 5. 辅助工具：`auto_fill_node_names.py`

`nodes.yaml` 里 `node_name` 留 `TODO_FILL` 的项，可以用这个工具**自动探测**：

```bash
# dry-run, 只看候选不改 yaml
python3 src/launch_manager/scripts/auto_fill_node_names.py --dry-run

# 真起 launch, 启发式回填 yaml (会自动备份 .bak)
python3 src/launch_manager/scripts/auto_fill_node_names.py --apply

# 只处理某个名字
python3 src/launch_manager/scripts/auto_fill_node_names.py --apply --only behavior_tree_guo
```

## 6. 故障排查

| 现象 | 原因 / 处理 |
|---|---|
| `rosservice call /onekey/toggle` 报 service 不存在 | supervisor 没启起来，看 roslaunch 自己的日志；多半是 yaml 路径错了 |
| headed 节点终端弹不出来 | `gnome-terminal` 没装，或 `DISPLAY` 不可用 |
| headed 节点弹出来但 cmd 立刻报错 | 检查 `cmd` 里 `source setup.bash` 那行，路径是否对；或 `workdir` 不存在 |
| toggle 之后 roscore 上有残留节点 | `node_name` 没填，`rosnode kill` 跳过了它；用 `pkill -9 -f <stop_keyword>` 兜底 |
| toggle 后 headed 窗口没自动关 | `sh/start_sh.sh` 没被 `exec` 起来，检查 `os.access(..., os.X_OK)` 权限 |
| `stop_keyword` 没命中 | `ps aux | grep roslaunch` 看真实命令行，keyword 要能唯一命中 |

## 7. 服务依赖

仅依赖 ROS 1 noetic（`roscpp`/`rospy`/`std_msgs`/`message_generation`/`diagnostic_msgs`）。
Python 端额外要 `pyyaml`。

## 8. 版本

- v1.x — Python supervisor（当前主用）
- v0.x — C++ 服务端（已废弃，文件保留供回退参考）