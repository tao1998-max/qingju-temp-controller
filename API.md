# 青桔温控 API 接口文档

适用固件 v1.37.0。面向程序 / AI 接入：HTTP JSON API（WiFi）+ Modbus RTU 从站（RS485）。
所有温度单位为 ℃，时间除注明外为秒。

---

## 1. HTTP API

### 1.1 基本信息

- 基础地址：`http://<设备IP>/` 或 `http://qingju-temp.local/`（mDNS，r7 起；设备设置页可查看 IP；配网热点模式下为 `http://192.168.4.1/`）
- 协议：HTTP/1.1，请求/响应体均为 JSON（OTA 上传除外），`Content-Type: application/json`
- 只读接口免登录；所有写入接口需先登录换取 session cookie
- 建议轮询频率：状态 1 秒/次，曲线 5 秒/次，不要高频并发请求

### 1.2 鉴权

管理密码默认 `admin123`（请首次登录后修改）。登录成功返回 `Set-Cookie: session=<token>; Path=/; HttpOnly; SameSite=Lax`，后续请求带上该 cookie。设备同一时间只保留一个有效 session，新登录使旧 session 失效；设备重启后 session 失效需重新登录。

```bash
# 登录（-c 保存 cookie）
curl -c cookies.txt -X POST http://192.168.1.50/api/login \
  -H 'Content-Type: application/json' -d '{"password":"admin123"}'
# {"ok":true}

# 带 cookie 写参数
curl -b cookies.txt -X POST http://192.168.1.50/api/params \
  -H 'Content-Type: application/json' -d '{"setpoint":180}'
# {"ok":true}
```

未登录访问需鉴权接口返回 `401 {"ok":false}`。

### 1.3 接口一览

| 方法 | 路径 | 鉴权 | 说明 |
|---|---|---|---|
| GET | `/` | 否 | Web 后台页面（HTML） |
| GET | `/api/status` | 否 | 实时状态 |
| GET | `/api/history` | 否 | 20 分钟温度曲线 |
| GET | `/api/params` | 否 | 常用参数 |
| POST | `/api/params` | 是 | 修改常用参数 / 启停 / 定时 |
| GET | `/api/program` | 否 | 程序段配方与运行状态 |
| POST | `/api/program` | 是 | 保存配方 / 程序启停指令 |
| GET | `/api/eng` | 是 | 工程参数 |
| POST | `/api/eng` | 是 | 修改工程参数 / 启动自整定 |
| POST | `/api/login` | 否 | 登录 |
| GET | `/api/session` | 否 | 查询登录状态 |
| POST | `/api/logout` | 是 | 退出登录 |
| POST | `/api/restart` | 是 | 重启设备（波特率/校验改后生效） |
| POST | `/api/password` | 是 | 修改管理密码 |
| GET | `/api/wifi/scan` | 否 | 扫描 WiFi |
| POST | `/api/wifi` | 是 | 保存 WiFi 并连接 |
| POST | `/api/ota` | 是 | 上传 app 固件升级（multipart） |

写入接口均为**部分更新**：只传要改的字段，未传字段不变。数值超范围会被设备钳位到合法范围（`paramsValidate`），不会报错；请以回读值为准。

### 1.4 GET /api/status — 实时状态

```bash
curl http://192.168.1.50/api/status
```

```json
{
  "version": "v1.37.0",
  "pv": 186.5,
  "sp": 200.0,
  "output": 72,
  "outOn": true,
  "run": true,
  "alarmHi": 220.0,
  "alarmLo": -50.0,
  "fault": 0,
  "alarmAny": false,
  "timerSec": 5400,
  "timerEnable": true,
  "delta": 13.5,
  "heap": 113020,
  "authed": false,
  "uptime": 3600,
  "wifi": {"connected": true, "ssid": "Home", "ip": "192.168.1.50", "rssi": -55, "ap": false, "apName": "QingJu-Temp-XXXX"}
}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| version | string | 固件版本 |
| pv | number\|null | 当前温度 ℃；传感器故障时为 null |
| sp | number | 设定温度 ℃ |
| output | number | PID 输出功率 %（0~100） |
| outOn | bool | 加热输出当前是否导通（时间比例脉冲的瞬时状态） |
| run | bool | 是否运行中（false = 已停止，加热关闭） |
| alarmHi / alarmLo | number | 报警上限 / 下限 ℃ |
| fault | number | 故障码：0 无，1 采集模块离线，2 传感器断线/超范围，3 IO 模块离线 |
| alarmAny | bool | 是否有任一报警/故障 |
| timerSec | number | 定时停止剩余秒数，0 = 未启动 |
| timerEnable | bool | 定时模式开关 |
| progState | number | 程序状态：0 未运行 1 运行 2 暂停 3 已完成 |
| progRecipe / progSeg | number | 当前配方号 / 段号（均 0 起） |
| progSp | number | 当前有效设定值 ℃（程序运行时为插值设定） |
| progSegRemainSec / progTotalRemainSec | number | 本段 / 总剩余秒数 |
| progSegType | number | 段类型：1 升温 0 保温 -1 降温 |
| progWaiting | bool | 等待带生效中（等到温才切段） |
| progEnabled | bool | 程序段总开关（默认关；关时主页无程序入口、程序不能启动） |
| delta | number\|null | 设定 − 当前温差 ℃；传感器故障时 null |
| heap | number | 空闲堆内存字节（调试用） |
| authed | bool | 当前请求是否已登录 |
| uptime | number | 开机运行秒数 |
| wifi.connected | bool | 是否已连接路由器 |
| wifi.enabled | bool | WiFi 总开关（设备设置页；关时后台不可达） |
| wifi.ssid / ip / rssi | string/string/number | 当前 WiFi 名 / 设备 IP / 信号 dBm |
| wifi.ap / apName | bool/string | 配网热点是否开启 / 热点名 |

### 1.5 GET /api/history — 温度曲线

最近 20 分钟、每 5 秒一个点，共 240 点，旧→新排列；无数据点为 null。

```json
{"sp": 200.0, "pts": [60.0, 61.2, null, "... 共240个"], "spPts": [200.0, 200.0, null, "... 共240个"]}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| sp | number | 当前有效设定温度 ℃（程序运行时为插值设定值） |
| pts | array | 240 个温度值或 null，间隔 5 秒 |
| spPts | array | 240 个有效设定值或 null（程序斜坡曲线） |

### 1.6 GET /api/params — 常用参数

```json
{
  "setpoint": 200.0, "alarmHi": 220.0, "alarmLo": -50.0,
  "run": true, "brightness": 80, "volume": 60,
  "soundOn": true, "alarmBeep": true, "sleepMin": 0,
  "timerEnable": true, "timerMin": 90, "timer": "01:30", "timerH": 1, "timerM": 30,
  "spMin": -50.0, "spMax": 400.0
}
```

### 1.7 POST /api/params — 修改常用参数

请求体为 JSON 对象，字段均可选：

| 字段 | 类型 | 范围 | 说明 |
|---|---|---|---|
| setpoint | number | spMin~spMax | 设定温度 ℃ |
| alarmHi / alarmLo | number | -50~450 | 报警上限 / 下限 ℃（下限须小于上限） |
| run | number/bool | 0/1 | 1 启动运行，0 停止（关加热） |
| brightness | number | 10~100 | 屏幕亮度 % |
| volume | number | 0~100 | 提示音音量 % |
| soundOn | number/bool | 0/1 | 提示声音开关 |
| alarmBeep | number/bool | 0/1 | 报警蜂鸣开关 |
| sleepMin | number | 0~120 | 息屏分钟，0 = 不息屏 |
| timerEnable | number/bool | 0/1 | 定时模式开关；关时取消倒计时 |
| timer | string | "HH:MM" 00:00~23:59 | 定时停止整体时间（00:00 = 取消）；与下面旧字段同时传时以此为准 |
| timerH | number | 0~23 | 定时停止·小时段（兼容旧版，与 timerM 组合） |
| timerM | number | 0~59 | 定时停止·分钟段；0时0分 = 取消定时 |
| timerMin | number | 0~1439 | 定时停止总分钟（兼容旧版；与 timerH/timerM 同时传时以时/分段为准） |

说明：传 `timer:"HH:MM"` 即按整体时间启动倒计时；兼容旧版传 `timerH`/`timerM` 任一按两段组合（缺失段按 0）；定时模式关闭时倒计时不生效。倒计时不持久化，重启后清零。

```bash
# 设定 180℃ 并启动 1 小时 30 分钟后自动停止
curl -b cookies.txt -X POST http://192.168.1.50/api/params \
  -H 'Content-Type: application/json' \
  -d '{"setpoint":180,"timerEnable":1,"timer": "01:30", "timerH":1,"timerM":30}'
# {"ok":true}
```

### 1.8 GET /api/eng — 工程参数（需登录）

```json
{
  "kp": 18.0, "ki": 0.35, "kd": 30.0, "cycleSec": 4, "outMax": 100,
  "spMin": -50.0, "spMax": 400.0, "sensorOffset": 0.0, "filterK": 0.30,
  "overTempCut": true,
  "slaveId": 1, "slaveBaud": 9600, "slaveParity": 0,
  "acqId": 2, "acqBaud": 9600, "acqParity": 0, "acqFunc": 3,
  "acqRegAddr": 0, "acqFormat": 0, "acqByteOrder": 0,
  "acqPollMs": 500, "acqTimeoutMs": 300, "acqRetries": 2,
  "ioId": 3, "ioCoilAddr": 0, "ioAlarmAddr": 1, "ioFunc": 5
}
```

### 1.9 POST /api/eng — 修改工程参数（需登录）

字段均可选，响应 `{"ok":true,"note":"baud/parity take effect after reboot"}`。波特率/校验位改后重启生效。

| 字段 | 类型 | 范围/枚举 | 说明 |
|---|---|---|---|
| kp / ki / kd | number | ≥0 | PID 参数 |
| cycleSec | number | 2~60 | 控制周期秒 |
| outMax | number | 0~100 | 输出上限 % |
| spMin / spMax | number | -300~2000 | 设定温度下限 / 上限 ℃ |
| sensorOffset | number | -10~10 | 温度修正 ℃ |
| filterK | number | 0.05~1 | 温度滤波系数 |
| overTempCut | number/bool | 0/1 | 超温断电开关 |
| alarmCoil | number/bool | 0/1 | 报警线圈开关（可选，默认 0 关闭：不驱动 IO 模块报警线圈） |
| slaveId | number | 1~247 | 对外 Modbus 从站地址 |
| slaveBaud | number | 9600/19200/38400/57600/115200 | 对外从站波特率（重启生效） |
| slaveParity | number | 0 无 / 1 偶 / 2 奇 | 对外从站校验（重启生效） |
| acqId | number | 1~247 | 采集模块地址 |
| acqBaud / acqParity | number | 同上 | 采集总线波特率 / 校验（重启生效） |
| acqFunc | number | 3 / 4 | 采集功能码（保持/输入寄存器） |
| acqRegAddr | number | 0~65535 | 温度寄存器地址 |
| acqFormat | number | 0 整数÷10，1 整数÷100，2 整数，3 浮点32，4 无符号÷10 | 温度数据格式 |
| acqByteOrder | number | 0 ABCD，1 CDAB，2 BADC，3 DCBA | 32 位字节序（浮点时） |
| acqPollMs | number | 100~5000 | 采集轮询周期 ms |
| acqTimeoutMs | number | 50~5000 | 采集超时 ms |
| acqRetries | number | 0~5 | 采集重试次数 |
| ioId | number | 1~247 | IO 模块地址 |
| ioCoilAddr | number | 0~65535 | 加热线圈地址 |
| ioAlarmAddr | number | 0~65535 | 报警线圈地址 |
| ioFunc | number | 5 / 6 / 15 | IO 写功能码 |
| autoTune | number | 1 | 传 1 启动 PID 自整定（设备会主动升降温） |

⚠️ 工程参数错误可能导致采不到温度或加热失控，AI/程序修改前应向用户确认。

### 1.10 鉴权相关

```bash
# 登录
POST /api/login        {"password":"admin123"}        -> {"ok":true} + Set-Cookie
# 查询状态
GET  /api/session                                       -> {"ok":true,"authed":true}
# 退出
POST /api/logout        {}                             -> {"ok":true}
# 改密码（需登录，至少 4 位）
POST /api/password      {"password":"newpass"}         -> {"ok":true}
```

### 1.11 WiFi

```bash
# 扫描（免登录；按信号强度排序、去重）
GET /api/wifi/scan
# {"nets":[{"ssid":"Home","rssi":-55,"open":false},{"ssid":"Guest","rssi":-70,"open":true}]}

# 保存并连接（需登录）；连接后设备 IP 可能变化
POST /api/wifi  {"ssid":"Home","password":"wifi密码"}  -> {"ok":true}
```

配网流程：首次开机自动开热点 `QingJu-Temp-XXXX`（密码 `12345678`），连上后访问 `192.168.4.1`；STA 断开 60 秒自动重开热点。

### 1.12 OTA 升级（需登录）

上传 **app 固件**（`temp-controller-app-vX.Y.Z.bin`，不是 factory 整包），multipart 表单字段名 `fw`。升级成功设备自动重启。

```bash
curl -b cookies.txt -F fw=@temp-controller-app-v1.37.0.bin http://192.168.1.50/api/ota
# {"ok":true,"note":"rebooting"}
```

非 multipart 的 POST（如 JSON）不会触发上传，返回 400 `{"ok":false,"err":"multipart"}`。

### 1.13 错误响应

| HTTP | 响应体 | 含义 |
|---|---|---|
| 401 | `{"ok":false}` | 未登录或密码错误 |
| 429 | `{"ok":false,"err":"locked"}` | 登录失败 5 次，锁定 60 秒 |
| 400 | `{"ok":false,"err":"length 4..32"}` | 新密码长度不在 4..32 位 |

---


### 1.14 GET/POST /api/program — 程序段（斜坡-保温）

4 组配方 × 16 段，每段 `target` 目标温度 ℃ + `durMin` 时长分钟（0~1439，0 跳过该段）。
段内设定值从上段目标线性插值到本段目标喂 PID；首段从当前温度起步。保温段目标与上段相同。
程序结束自动关输出。`enabled` 程序段总开关（默认关，与设备参数页「程序段开关」/ Web 后台开关同一开关；关时启动指令被忽略、运行中的程序停止，打开后主页出现程序入口）。`waitEnable` 等待带：段结束时温度未进入目标 ±`waitBand` ℃ 内则保持
设定值等待到温再切段（温度优先）。`resumeEnable` 断电恢复段号进度。

```bash
curl http://192.168.1.50/api/program
# 保存配方1并启动（需登录 Cookie）
curl -X POST http://192.168.1.50/api/program -H 'Content-Type: application/json' \
  -H 'Cookie: session=<登录后Cookie>' \
  -d '{"enabled":1,"recipe":0,"segCount":4,"waitEnable":1,"waitBand":3,"resumeEnable":1,
       "segs":[{"target":60,"durMin":30},{"target":60,"durMin":30},
               {"target":100,"durMin":30},{"target":100,"durMin":60}],"cmd":"start"}'
```

POST 字段均可部分更新：`enabled` 0/1（总开关，可与 `cmd:"start"` 同请求先开后启）、`recipe` 0~3（同时切换当前配方）、`segCount` 1~16、
`waitEnable`/`resumeEnable` 0/1、`waitBand` ℃、`segs` 段数组（按序覆盖，缺省段保留原值）、
`cmd`：`start`/`pause`/`resume`/`stop`/`skip`。返回与 GET 相同的完整程序状态+全部配方。

## 2. Modbus RTU 从站

- 物理口：对外 RS485（UART0，TX=IO43 / RX=IO44），自动方向收发器
- 从站地址默认 1，波特率默认 9600，8N1（均可在工程参数修改，重启生效）
- 支持功能码：FC01 读线圈、FC03 读保持寄存器、FC04 读输入寄存器、FC05 写单线圈、FC06 写单寄存器、FC15 写多线圈、FC16 写多寄存器
- 单次读/写寄存器最多 32 个（段表 100~131 可一次 FC16 写完）；非法地址回 `ILLEGAL_DATA_ADDRESS`，非法值回 `ILLEGAL_DATA_VALUE`；FC16 全有全无（任一非法整包回滚）
- 温度类寄存器为实际值 ×10 的有符号整数（如 1865 = 186.5℃）；传感器故障时 PV 寄存器为 0x7FFF

### 2.1 线圈（FC01/05/15）

| 地址 | 读写 | 说明 |
|---|---|---|
| 0 | R/W | 运行开关（1 运行 / 0 停止） |
| 1 | R/W | 自整定：写 1 启动，读为是否整定中 |
| 2 | R/W | 制冷模式（1 制冷 / 0 加热） |
| 16 | R | 任一报警/故障 |
| 17 | R | 传感器故障 |
| 18 | R | 加热输出导通中 |
| 19 | R | 自整定中 |
| 20 | R | 传感器正常 |

### 2.2 保持寄存器（FC03/06/16）

| 地址 | 读写 | 说明 | 缩放/范围 |
|---|---|---|---|
| 0 | R/W | 设定温度 | ×10，spMin~spMax |
| 1 | R/W | 比例 P | ×100，0~200 |
| 2 | R/W | 积分 I | ×1000，0~10 |
| 3 | R/W | 微分 D | ×100，0~500 |
| 4 | R/W | 输出上限 % | ×10，0~100 |
| 5 | R/W | 控制周期秒 | 2~60 |
| 6 | R/W | 报警上限 ℃ | ×10，-50~450 |
| 7 | R/W | 报警下限 ℃ | ×10，-50~450 |
| 8 | R/W | 偏差报警（已移除，写忽略） | — |
| 9 | R/W | 温度修正 ℃ | ×10，-10~10 |
| 10 | R/W | 从站地址 | 1~247，重启生效 |
| 11 | R/W | 从站波特率码 | 0=9600 1=19200 2=38400 3=57600 4=115200，重启生效 |
| 12 | R/W | 采集模块地址 | 1~247 |
| 13 | R/W | 温度寄存器地址 | 0~65535 |
| 14 | R/W | 采集缩放除数 | 1~1000 |
| 15 | R/W | 采集波特率码 | 同 11，重启生效 |
| 16 | R/W | 屏幕亮度 | 16~255 |
| 17 | R/W | 采集功能码 | 3 / 4 |
| 18 | R/W | 采集轮询周期 ms | 100~5000 |
| 19 | R/W | 采集数据类型 | 0 有符号 1 无符号 2 浮点 |
| 20 | R/W | 字节序 | 0 ABCD 1 CDAB 2 BADC 3 DCBA |
| 21 | R/W | IO 模块地址 | 1~247 |
| 22 | R/W | 加热线圈地址 | 0~65535 |
| 23 | R/W | 报警线圈地址 | 0~65535 |
| 24 | R/W | IO 写功能码 | 5 / 6 / 15 |
| 25 | R/W | 控制模式（固定 PID，写忽略） | — |
| 26 | R/W | 手动输出（已移除，写忽略） | — |
| 27 | R/W | 超温断电开关 | 0/1 |
| 28 | R/W | 滤波系数 | ×100，5~100 |
| 29 | R/W | 息屏分钟 | 0~120，0 不息屏 |
| 30 | R/W | 从站校验 | 0 无 1 偶 2 奇，重启生效 |
| 31 | R/W | 采集校验 | 0 无 1 偶 2 奇，重启生效 |
| 32 | R/W | 采集数据格式 | 0 整数÷10 1 整数÷100 2 整数 3 浮点32 4 无符号÷10 |
| 33 | R/W | 采集超时 ms | 50~5000 |
| 34 | W | 恢复出厂：写 0xA55A 触发并重启 | 读恒 0 |
| 35 | R/W | 采集重试次数 | 0~5 |
| 36 | R/W | 输出下限 % | ×10，0~100 |
| 37 | R/W | 提示声音开关 | 0/1 |
| 38 | R/W | 音量 % | 0~100 |
| 39 | R/W | 报警蜂鸣开关 | 0/1 |
| 40 | R/W | 设定下限 ℃ | ×10，-300~1999 |
| 41 | R/W | 设定上限 ℃ | ×10，-299~2000 |
| 42 | R/W | 定时停止：读剩余分钟，写 N 分钟启动（须先开定时模式），写 0 取消 | 0~1440 |
| 43 | R/W | 定时模式开关 | 0/1，关时取消倒计时 |
| 44 | R/W | 程序当前配方号 | 0~3，写切换配方 |
| 45 | R/W | 程序状态/指令 | 读：0 未运行 1 运行 2 暂停 3 完成；写：1 启动 2 暂停 3 继续 4 停止 5 跳段 |
| 46 | R/W | 等待带开关 | 0/1 |
| 47 | R/W | 等待带宽 ℃ | ×10，5~500 |
| 48 | R/W | 当前配方段数 | 1~16 |
| 49 | R/W | 断电恢复开关 | 0/1 |
| 50 | R/W | 程序段总开关 | 0/1，默认 0；关时写 45 启动被拒绝、运行中程序停止 |
| 100~131 | R/W | 当前配方段表：偶地址=段目标温度 ℃×10（有符号），奇地址=段时长分钟 | 段 i 在 100+2i / 101+2i，时长 0~1439 |

### 2.3 输入寄存器（FC04，只读）

| 地址 | 说明 | 缩放 |
|---|---|---|
| 0 | 当前温度 PV ℃ | ×10，故障 0x7FFF |
| 1 | 原始温度（修正前）℃ | ×10 |
| 2 | 采集原始寄存器值 | — |
| 3 | 输出功率 % | ×10 |
| 4 | 状态位（见下） | 位域 |
| 5 | 采集成功计数 | 低 16 位 |
| 6 | 采集失败计数 | 低 16 位 |
| 7 | 运行分钟数 | — |
| 8 | 故障码 | 0 无 1 采集离线 2 传感器断线 3 IO 离线 |
| 9 | 设定温度 ℃ | ×10 |
| 10 | 固件主版本 | — |
| 11 | 固件次版本 | — |
| 12 | 固件修订版 | — |
| 13 | 程序状态 | 0 未运行 1 运行 2 暂停 3 完成 |
| 14 | 程序配方号 | 0~3 |
| 15 | 程序段号 | 0 起 |
| 16 | 本段剩余分钟 | 向上取整 |
| 17 | 程序有效设定值 ℃ | ×10 |
| 18 | 程序总剩余分钟 | 向上取整 |
| 19 | 段类型+等待 | 低字节有符号：1 升温 0 保温 -1 降温；bit8=等待到温 |

状态位（输入寄存器 4）：bit0 传感器正常，bit1 传感器故障，bit2 超上限报警，bit3 低于下限报警，bit4 保留（恒 0），bit5 输出导通，bit6 自整定中，bit7 运行中，bit8 IO 模块故障，bit9 制冷模式，bit10 保留（恒 0），bit11 程序运行中，bit12 程序暂停中。

### 2.4 Modbus 示例

```text
读当前温度：  01 04 00 00 00 01 + CRC     -> PV×10
写设定温度180℃：01 06 00 00 07 08 + CRC   (1800 = 0x0708)
启动运行：    01 05 00 00 FF 00 + CRC
停止运行：    01 05 00 00 00 00 + CRC
开定时模式并设90分钟：01 06 00 2B 00 01 + CRC；01 06 00 2A 00 5A + CRC
启动程序配方1：01 06 00 32 00 01 + CRC（先开总开关）；01 06 00 2C 00 00 + CRC；01 06 00 2D 00 01 + CRC
读程序状态：  01 04 00 0D 00 07 + CRC     -> 输入寄存器13~19
```

---

## 3. AI / 程序接入建议

1. **发现设备**：在局域网扫描 80 端口，或从设备设置页读取 IP；配网模式固定 `192.168.4.1`。
2. **读状态**：`GET /api/status` 免登录，1 秒轮询即可；`pv=null` 或 `fault!=0` 表示传感器/模块异常，不要据此继续加热控制。
3. **写控制**：先 `POST /api/login` 保存 cookie，再 `POST /api/params` 部分更新；写后 `GET /api/params` 回读确认（超范围会被钳位）。
4. **安全边界**：改设定温度、启停、定时属常用操作；工程参数（PID、采集/IO 配置、自整定、OTA、恢复出厂）影响加热安全，执行前应向用户确认。设备自身有超温断电、故障自动关加热等保护，但不能替代操作确认。
5. **Modbus 优先场景**：PLC/HMI 集成用 Modbus RTU；AI/脚本集成用 HTTP JSON，两者状态一致、互相同步。
