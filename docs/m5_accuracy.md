# M5 精度对比实验（FP32 vs INT8 权重量化粒度）

实验脚本：`tools/accuracy_study.py`（纯 PC 侧 Python，复用 `export_model.py` 的
TinyCNN 定义、min/max 激活校准与 `ref_infer.py` 的整数推理管线）。

## 实验设置

- 模型：M4 Tiny CNN（conv1 16@3x3 → ReLU+pool2x2 → conv2 32@3x3 → ReLU+pool2x2 → fc 10），Adam 训练 4 epoch（seed 42），与 `export_model.py` 完全一致。
- 数据：MNIST 完整测试集 **10000 张**（`build/data` 缓存）。
- 激活量化：三组共享同一套 per-tensor 非对称 INT8（前 400 张测试样本 min/max 校准），输入 `q = px - 128`；控制变量，只改权重粒度。
- 权重量化：对称 INT8（zp_w = 0）。
  - per-tensor：每层一个 scale = max\|W\|/127。
  - per-channel：每个输出通道 scale = max\|W[oc]\|/127（即 `model.bin` 现行管线）。
- INT8 推理：`ref_infer.py` 的 bit-exact 整数管线（zp 折叠进 bias、m0/rshift requantize、ReLU clamp、2x2 max pool），批量向量化实现。

## 结果

| 组 | 权重粒度 | 激活量化 | 样本数 | 正确数 | 准确率 | FP32 逐样本不一致 | 最大 logits 偏差 |
|---|---|---|---|---|---|---|---|
| A | FP32（基线） | — | 10000 | 9859 | 98.59% | — | — |
| B | per-tensor INT8 | per-tensor INT8 | 10000 | 9853 | 98.53% | 8 (0.08%) | 1.599 |
| C | per-channel INT8 | per-tensor INT8 | 10000 | 9853 | 98.53% | 6 (0.06%) | 1.599 |

最大 logits 偏差 = max\|FP32 logit − (q − zp)·s\|（反量化含零点，全测试集逐样本最大值）；
per-channel 的平均偏差为 0.0573，per-tensor 为 0.0599，
最大偏差为 1.5989 vs 1.5989。

## 结论

- 激活量化方式三组一致，B vs C 之差完全来自权重粒度。
- per-channel 权重量化的准确率 98.53% 对比 per-tensor 的 98.53%，
  与 FP32 基线 98.59% 的差距分别为
  0.06 / 0.06 个百分点。
- 偏差指标（逐样本不一致 8 vs 6、
  mean_logit_dev 0.0599 vs 0.0573、
  max_logit_dev 1.5989 vs 1.5989）显示 per-channel 更贴近 FP32；
  准确率持平（差距 ≤ 0.1 pp），`model.bin` 沿用 per-channel 粒度（逐通道 scale 信息
  可被 GEMM 逐行使用，且不劣于 per-tensor）。

## 严谨性说明

- 激活 min/max 校准沿用 `export_model.py`（即 `model.bin`）的既有口径：**测试集前
  400 张**。与已发布模型口径一致便于对照，但校准样本仍参与评测；论文写作时
  建议改用训练集切片校准，或在评测中排除这 400 张。

原始数据：`build/m5_accuracy.csv`。复现命令：
`cd tools && uv run python accuracy_study.py --epochs 4 --samples 10000`
