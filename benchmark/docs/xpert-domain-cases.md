# xpert 十域基准用例

`bench_entry.cpp` 在原有洗衣机规则用例和贝叶斯组件用例之外，增加其余九个域的
规则用例，以及十个域各一条贝叶斯闭环用例。

| 域 | 规则用例 | 贝叶斯用例 |
|---|---|---|
| 洗衣机 | `rule_pipeline_1`、`rule_pipeline_8` | `washing_bayes_loop` |
| 烘干机 | `dryer_rule` | `dryer_bayes_loop` |
| 洗碗机 | `dishwasher_rule` | `dishwasher_bayes_loop` |
| 冰箱 | `refrigerator_rule` | `refrigerator_bayes_loop` |
| 空调模式 | `hvac_rule` | `hvac_bayes_loop` |
| 热水器 | `water_heater_rule` | `water_heater_bayes_loop` |
| 灌溉 | `irrigation_rule` | `irrigation_bayes_loop` |
| 电动车充电 | `ev_charging_rule` | `ev_charging_bayes_loop` |
| 维护 | `maintenance_rule` | `maintenance_bayes_loop` |
| 事件分诊 | `triage_rule` | `triage_bayes_loop` |

规则用例检查固定输入对应的输出。贝叶斯用例在每次调用中构造内存模型，检查初始推断、
应用一次反馈、再检查推断结果发生预期变化；因此它们的耗时包括模型构造、两次推断、
反馈和检查，不是单次推断耗时。模型构造不读取文件。洗衣机使用专门构造的最小模型，
其余九域使用各自的均匀先验示例模型；这些用例不代表真实训练模型的精度或资源需求。
已有的字节加载和导出组件用例仍保留，并只使用内存中的字节。

Linux 构建包含全部 **28 个用例**（13 个规则、15 个贝叶斯和状态组件）。
裸机构建默认只包含 13 个规则用例；定义 `XPERT_BENCH_BAYES` 可以尝试编译剩余用例，
但现有裸机模块的 Flash/RAM 槽、C++ 初始化及堆支持必须先由目标环境确认，
不能将规则专用构建视为双引擎通过。

## 上板候选

仓库根目录 `metadata.json` 的 `on_board_validation` 预先选择了以下仿真通过的核心；
上板由提交信息中的 `:fire:` 和 `workflow_triggers.on_board` 共同触发：

| 配置核心 | CI 目标 | 仿真依据 |
|---|---|---|
| cortex-a7 | MYIR 3506 | QEMU 用户态 |
| cortex-a53 | OrangePi H6 | QEMU 用户态 |
| cortex-a55 | OrangePi RK3566 | QEMU 用户态 |
| cortex-a76 | OrangePi RK3588 | QEMU 用户态 |
| cortex-m3 | STM32F205 | Renode STM32F207ZG 替代型号 |
| cortex-m7 | STM32F767IG | Renode NUCLEO-F767ZI 替代板 |

真实上板（run 51516917122）中，A7/A53/A55/A76 的 28 个用例全部通过，M3、M7 的 13 个规则用例通过。
STM32U575（cortex-m33）的规则专用镜像为 9356 字节，超出上板机配置的 8192 字节安全槽，
未被烧录，因此已移出候选；槽大小不由本项目决定，也不会调整。

QEMU A 核仿真只覆盖 CPU 和 Linux 用户态，不是完整板卡仿真。Cortex-M 使用独立仿真
启动、堆和链接配置，不等同于 CI 使用的算法模块。M3/M7 的替代型号也不等同于 CI
目标。候选选择中的 `11.3.rel1` 来自 CI 平台矩阵，而本次仿真分别使用 GCC 13
（Linux）和 GCC 14.3（Cortex-M）。这些候选均未因此获得真实板端通过结论。

本次 M4/M23 的保守 32 KiB 内存模型，以及通用 M0 仿真模型未跑通完整双引擎，
因此未加入；x86_64 是主机而非板卡。A76 在当前 CI 映射中只会选择 RK3588，
不会自动选择同核的树莓派 5。后续开启上板前仍须处理项目 Y5 门禁，并核实实际
板端路由、算法模块容量及运行时支持。

## 校验完整结果

构建 Linux benchmark 后，可在 `benchmark/` 中运行：

```sh
python3 script/check_domains.py -- ./build/Release/benchmark
```

交叉编译 Linux 程序可通过 QEMU 用户态运行，例如：

```sh
python3 script/check_domains.py -- qemu-aarch64 -cpu cortex-a55 \
  -L /path/to/aarch64-sysroot /path/to/benchmark
```

校验器要求进程成功退出、协议完整，且每个用例各有一条 `REPEAT` 和 `RESULT`；
`python3 -m unittest discover -s script -p test_check_domains.py` 验证校验器的正反例。
QEMU 用户态仅验证 CPU/用户态行为，不代表对应物理板的固件、外设或部署路线通过；
模拟器的计时也不能作为真机性能结论。
