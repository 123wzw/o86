# Edge Gateway - 边缘物联网网关

一款运行在ARM开发板上的轻量级边缘网关，集成MQTT Broker、Lua规则引擎、Modbus TCP采集和云端HTTPS上报功能。

## 功能特性

- **轻量级MQTT Broker** - 纯C实现，支持MQTT 3.1.1协议，内置主题订阅/发布引擎
- **Lua规则引擎** - 嵌入式Lua 5.3脚本引擎，支持灵活的规则处理（如温度>50度触发报警）
- **Modbus TCP驱动** - 支持多PLC设备轮询采集，多种数据类型转换
- **HTTPS云端上报** - 基于libcurl的HTTPS客户端，支持SSL证书认证，异步队列上传
- **CLI调试工具** - 本地规则脚本测试、交互式REPL、规则列表管理

## 项目结构

```
.
├── include/                    # 头文件
│   ├── common.h               # 公共定义
│   ├── mqtt_broker.h          # MQTT Broker接口
│   ├── rule_engine.h          # 规则引擎接口
│   ├── modbus_tcp.h           # Modbus TCP接口
│   ├── plc_driver.h           # PLC驱动接口
│   ├── https_client.h         # HTTPS客户端接口
│   ├── cloud_manager.h        # 云端管理接口
│   ├── gateway_config.h       # 配置解析接口
│   └── rule_cli.h             # CLI工具接口
├── src/
│   ├── core/                   # C核心模块
│   │   ├── main.c             # 网关主程序入口
│   │   ├── mqtt_broker.c      # MQTT Broker实现
│   │   ├── mqtt_protocol.c    # MQTT协议解析
│   │   ├── gateway_config.c   # 配置文件解析
│   │   └── utils.c            # 工具函数
│   ├── lua/                    # Lua引擎集成
│   │   ├── rule_engine.c      # 规则引擎核心
│   │   └── lua_binding.c      # C-Lua绑定
│   ├── modbus/                 # Modbus TCP驱动
│   │   ├── modbus_tcp.c       # Modbus协议实现
│   │   └── plc_driver.c       # PLC设备管理
│   ├── https/                  # HTTPS客户端
│   │   ├── https_client.c     # HTTPS请求封装
│   │   └── cloud_upload.c     # 云端上传队列
│   └── cli/                    # CLI工具
│       ├── main.c             # CLI入口
│       └── rule_cli.c         # CLI命令实现
├── lua/
│   ├── libs/                   # Lua标准库
│   │   ├── utils.lua          # 工具函数库
│   │   └── alarm.lua          # 报警管理库
│   └── rules/                  # 规则脚本目录
│       ├── temperature_alarm.lua    # 温度报警规则
│       ├── humidity_monitor.lua     # 湿度监控规则
│       ├── pressure_monitor.lua     # 压力监控规则
│       ├── advanced_temperature.lua # 高级温度监控
│       └── data_logger.lua          # 数据记录规则
├── conf/
│   └── gateway.conf          # 网关配置文件
├── examples/
│   └── test_data.txt         # 测试数据示例
├── Makefile                   # 构建系统
└── README.md                  # 本文档
```

## 依赖要求

- GCC 4.9+ 或 ARM交叉编译器 (arm-linux-gnueabihf-gcc)
- Lua 5.3+ 开发库 (`liblua5.3-dev`)
- libcurl 开发库 (`libcurl4-openssl-dev`)
- OpenSSL 开发库 (`libssl-dev`)
- pthread 线程库

## 编译

### x86平台编译（开发调试）

```bash
# 安装依赖
sudo apt-get install liblua5.3-dev libcurl4-openssl-dev libssl-dev

# 编译
make
```

### ARM平台交叉编译（部署到开发板）

```bash
# 安装交叉编译器
sudo apt-get install gcc-arm-linux-gnueabihf

# 交叉编译（需先在ARM系统根目录中安装Lua和curl开发库）
make TARGET_ARCH=armv7l
```

编译产物位于 `bin/` 目录：
- `bin/edge-gateway` - 网关主程序
- `bin/rule-cli` - 规则调试CLI工具

### 可选编译选项

```bash
# 调试版本（含调试符号）
make CFLAGS="-g -O0 -Wall -DDEBUG"

# 指定Lua头文件路径
make LUA_INC=/usr/local/include/lua5.3

# 清理
make clean
```

## 安装

```bash
# 安装到系统
sudo make install

# 卸载
sudo make uninstall
```

## 快速开始

### 1. 测试规则脚本（开发阶段）

```bash
# 使用默认测试数据
./bin/rule-cli test lua/rules/temperature_alarm.lua

# 使用自定义测试数据
./bin/rule-cli test lua/rules/temperature_alarm.lua examples/test_data.txt

# 查看规则列表
./bin/rule-cli list lua/rules

# 启动交互式Lua REPL
./bin/rule-cli repl
```

### 2. 配置网关

编辑 `conf/gateway.conf`，配置：
- MQTT Broker端口
- Lua库和规则路径
- 云端IoT Hub地址和认证信息
- PLC设备连接信息和采集标签

### 3. 启动网关

```bash
# 前台运行
./bin/edge-gateway -c conf/gateway.conf

# 指定MQTT端口
./bin/edge-gateway -p 1884

# 守护进程模式
./bin/edge-gateway -c conf/gateway.conf -d

# 查看帮助
./bin/edge-gateway -h
```

## Lua规则脚本开发

### 规则脚本结构

每个规则脚本必须定义 `process()` 函数，返回 `true` 表示规则匹配，`false` 表示不匹配。

```lua
-- 温度报警规则示例
function process()
    local temp = gw.get_tag("temperature")
    local device_id = gw.get_device_id()

    if temp > 50 then
        gw.log("error", "温度过高: " .. temp)
        gw.trigger_action("alarm", "critical:温度超过50度")
        return true
    end

    return false
end
```

### Lua API 参考

| 函数 | 说明 |
|------|------|
| `gw.log(level, message)` | 输出日志，level: info/warn/error/debug |
| `gw.get_tag(name)` | 获取标签值，自动识别数字/字符串类型 |
| `gw.get_tags()` | 获取所有标签的table |
| `gw.get_device_id()` | 获取当前设备ID |
| `gw.get_timestamp()` | 获取当前时间戳（毫秒） |
| `gw.trigger_action(action, params)` | 触发动作 |
| `gw.skip()` | 跳过后续规则执行 |

### 标准动作类型

| 动作 | 参数格式 | 说明 |
|------|----------|------|
| `alarm` | `level:message` | 发送报警，level: info/warning/critical |
| `publish` | `topic:payload` | 发布MQTT消息 |
| `log` | `message` | 记录日志 |

### Lua标准库

网关提供两个内置Lua库，可通过 `require` 加载：

```lua
local utils = require("utils")
local alarm = require("alarm")
```

**utils.lua 工具函数：**
- `clamp(value, min, max)` - 数值限制
- `map(value, in_min, in_max, out_min, out_max)` - 线性映射
- `moving_average(window_size)` - 移动平均滤波器
- `hysteresis(high, low, init)` - 滞回比较器
- `throttle(cooldown_ms)` - 节流函数

**alarm.lua 报警管理：**
- `alarm.high_alarm(tag, threshold, config)` - 高限报警
- `alarm.low_alarm(tag, threshold, config)` - 低限报警
- `alarm.range_alarm(tag, min, max, config)` - 范围报警
- `alarm.change_alarm(tag, max_rate, config)` - 变化率报警

## 配置文件说明

### [gateway] 段

```ini
[gateway]
mqtt_port = 1883                    # MQTT Broker端口
lua_lib_path = lua/libs             # Lua库路径
rules_path = lua/rules              # 规则脚本路径
log_file = /var/log/edge-gateway.log # 日志文件
log_level = 3                       # 日志级别
daemon = false                      # 是否守护进程运行
```

### [cloud] 段

```ini
[cloud]
url = https://iot.example.com       # 云端IoT Hub地址
auth_token = your_token             # 认证Token
device_id = edge-gateway-001        # 本网关ID
verify_peer = true                  # 验证服务器证书
verify_host = true                  # 验证主机名
timeout_ms = 10000                   # 请求超时
ca_cert = /path/to/ca.crt           # CA证书（可选）
client_cert = /path/to/client.crt   # 客户端证书（可选）
client_key = /path/to/client.key    # 客户端密钥（可选）
```

### [plc:<device_id>] 段

```ini
[plc:plc_oven]
host = 192.168.1.100                # PLC IP地址
port = 502                          # Modbus TCP端口
slave_id = 1                        # 从站ID
poll_interval = 1000                # 轮询间隔（毫秒）

# 标签格式: name, type, addr, count, data_type, scale, offset, slave_id
# type: hr(保持寄存器), ir(输入寄存器), coil(线圈), di(离散输入)
# data_type: uint16, int16, uint32, int32, float32, float64, coil, discrete
tag = temperature, hr, 0, 2, float32, 0.1, 0, 1
tag = humidity, hr, 2, 2, float32, 0.1, 0, 1
tag = heater_on, coil, 0, 1, coil, 1, 0, 1
```

## 云端API规范

### 遥测数据上报

**Endpoint:** `POST /api/telemetry`

**请求体：**
```json
{
    "device_id": "plc_oven",
    "timestamp": 1748688000000,
    "tags": {
        "temperature": 65.5,
        "humidity": 45.2,
        "pressure": 1.2,
        "heater_on": true
    }
}
```

### 报警上报

**Endpoint:** `POST /api/alarm`

**请求体：**
```json
{
    "device_id": "plc_oven",
    "timestamp": 1748688000000,
    "level": "critical",
    "message": "Temperature 65.5°C exceeds threshold on plc_oven",
    "tags": {
        "temperature": 65.5
    }
}
```

## MQTT 主题规范

| 主题 | 说明 |
|------|------|
| `telemetry/<device_id>` | 设备遥测数据 |
| `alarm/<device_id>/<level>` | 设备报警 |
| `data/log` | 规则数据记录 |

## CLI 工具参考

### test 命令 - 测试规则脚本

```bash
rule-cli test <script.lua> [data.txt] [--lib-path <path>]
```

测试规则脚本是否能正确执行和匹配。

### list 命令 - 列出规则

```bash
rule-cli list <rules_dir>
```

列出指定目录下所有已加载的规则及其优先级。

### repl 命令 - 交互式Lua环境

```bash
rule-cli repl [--lib-path <path>]
```

启动交互式Lua REPL，支持：
- 直接执行Lua代码
- `load <file>` 加载测试规则脚本
- `rules` 查看已加载规则
- `help` 查看帮助
- `quit` 退出

## ARM开发板部署

### 系统要求
- ARMv7架构（如Raspberry Pi, 工业开发板等）
- Linux 3.10+ 内核
- 至少32MB RAM，64MB Flash

### 部署步骤

1. 交叉编译网关程序
2. 复制 `bin/edge-gateway` 和 `bin/rule-cli` 到 `/usr/bin/`
3. 复制 `lua/` 目录到 `/usr/share/edge-gateway/`
4. 复制 `conf/gateway.conf` 到 `/etc/edge-gateway/`
5. 修改配置文件中的PLC地址和云端地址
6. 创建systemd服务自动启动

### systemd 服务示例

```ini
[Unit]
Description=Edge Gateway
After=network.target

[Service]
Type=simple
ExecStart=/usr/bin/edge-gateway -c /etc/edge-gateway/gateway.conf
Restart=always
RestartSec=5

[Install]
WantedBy=multi-user.target
```

## 数据流向

```
PLC设备 → Modbus TCP驱动 → 数据标签转换
                                    ↓
                          Lua规则引擎 → 报警/动作
                                    ↓
                          MQTT Broker ← 本地客户端
                                    ↓
                          HTTPS客户端 → 云端IoT Hub
```

## 性能指标

- MQTT Broker: 支持64个并发客户端，单消息处理<1ms
- Modbus采集: 单设备轮询周期可低至100ms
- Lua规则: 单规则执行<50μs，支持50+规则并行
- 内存占用: 运行时约10-15MB
- CPU占用: 典型负载<5%（ARM Cortex-A7 @ 800MHz）

## 常见问题

**Q: 如何添加新的规则？**

A: 在 `lua/rules/` 目录创建新的 `.lua` 文件，实现 `process()` 函数。网关启动时会自动加载。可选创建 `.desc` 文件添加描述，`.prio` 文件设置优先级（数字越小优先级越高）。

**Q: 规则如何进行单元测试？**

A: 使用 `rule-cli test` 命令，配合测试数据文件进行本地测试。也可以在REPL中交互式调试。

**Q: 如何支持其他工业协议？**

A: 参考 `src/modbus/` 的实现方式，添加新的协议驱动模块。数据采集完成后统一转换为 `eg_device_data_t` 格式即可接入规则引擎和云端上报。

## 许可证

本项目源代码遵循MIT许可证。
