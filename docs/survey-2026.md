# Small-sensor low-light photography, 2016-2026: what is worth trying on a PinePhone Pro

Date: 2026-12-21. Target: RK3399 (2x A72 1.8 GHz + 4x A53), 4 GB, Mali-T860 MP4, IMX258 13 MP, up to ~60 s background development.

Marking used throughout:

- **[V]** read from the source in this session (URL given).
- **[R]** recalled from the paper, not re-fetched in this session. Check before quoting.
- **[E]** my estimate or arithmetic.

## 1. Short answer

1. The published evidence says the 2017-to-2026 gap on a small sensor comes mostly from capture strategy, calibration and restraint in tone mapping, and only secondarily from big networks. The 2025 Adobe Indigo app (Levoy, Kainz) merges up to 32 underexposed frames, has no dedicated AI denoiser, and deliberately uses mild tone mapping [V].
2. The one learned component with a clear case on this hardware is a small sensor-specific denoiser after the merge: PMRID class, 3.6 GMACs per megapixel [V], about 3-7 s for 13 MP on the two A72 cores [E]. It should be trained or fine-tuned on our own bursts, with our long astro and tripod merges as ground truth.
3. Burst transformers, Restormer or NAFNet-64 denoisers, NTIRE winners and diffusion ISPs cost 10 to 10,000 times the budget of this phone, and their benchmark gains (0.2-0.9 dB on synthetic bursts) are not shown to transfer to another sensor.
4. Things I could not find: any public result on IMX258 specifically, and any measurement of a conv net on a T860 through Panfrost GLES compute. Both throughput figures for the GPU below are extrapolations.

## 2. Compute budget on this device

### 2.1 CPU (verified benchmark, my conversion)

Theoretical peak [E]: the A72 has two 128-bit FMLA pipes, so 2 x 4 fp32 lanes x 1.8 GHz = 14.4 GMAC/s per core, 28.8 GMAC/s for both big cores.

Measured, ncnn on NanoPC-T4 RK3399, 2 threads on the A72 pair, fp32 [V] https://github.com/Tencent/ncnn/blob/master/benchmark/README.md :

| Model | GMACs (224x224) [R] | Time [V] | Throughput [E] |
|---|---|---|---|
| VGG16 | 15.5 | 629 ms | 24.6 GMAC/s (Winograd 3x3 inflates this) |
| ResNet18 | 1.8 | 112 ms | 16 GMAC/s |
| ResNet50 | 4.1 | 293 ms | 14 GMAC/s |
| MobileNetV1 | 0.57 | 65 ms | 8.8 GMAC/s |
| MobileNetV2 | 0.30 | 52 ms | 5.8 GMAC/s |

Planning figures [E]: **15 GMAC/s for dense 3x3 convolutions, 6-9 GMAC/s for depthwise-separable networks** (PMRID and NAFNet are of the second kind).

- The four A53 add about 10 %: OrangePi 4 with 6 threads runs VGG16 in 581 ms against 629 ms [V].
- int8 gives 1.2-1.5x (ResNet50 293 to 225 ms, MobileNet 65 to 43 ms) [V].
- fp16 arithmetic is not available: the A72 is ARMv8.0 and lacks the v8.2 FP16 extension, so fp16 only saves memory [R].
- Sustained throttling in a phone body is not in these numbers. Assume 70 % [E].

### 2.2 GPU

- With the proprietary Android Vulkan driver, the same board's T860 runs VGG16 in 301 ms, ResNet50 in 176 ms, MobileNet in 36 ms [V, same ncnn page]. That is 51, 23 and 16 GMAC/s [E], about 1.7-2x the A72 pair.
- Mainline Mesa: PanVK is "for Bifrost and later", so no Vulkan on T860 [V] https://docs.mesa3d.org/drivers/panfrost.html . ncnn's GPU path is therefore unavailable.
- OpenCL: the current Mesa Panfrost page lists **OpenCL 3.0 through Rusticl for T760/T820/T830/T860/T880**, built with `-Dgallium-rusticl=true` [V, same page]. Older Mesa (26.0) docs said OpenCL was unsupported [V] https://sources.debian.org/src/mesa/26.0.1-2/docs/drivers/panfrost.rst . I found no report of it running a network on Midgard. Treat it as "listed, untested": check `clinfo` on the phone's Mesa version.
- GLES 3.1 compute on Panfrost: no published network benchmark found. Estimate 0.5-1x of the Vulkan blob figures, so **10-40 GMAC/s** [E], and only with hand-written compute shaders or a GL inference backend whose behaviour on Panfrost is unverified.

### 2.3 Budget

If 20-40 s of the minute goes to a network [E]:

- CPU: 20-40 s x 7-15 GMAC/s = 140-600 GMACs, that is **11-46 GMACs per sensor megapixel** for 13 MP.
- GPU, if it works: perhaps 2x that.
- Memory forces tiling. One 16-channel fp32 feature map at 13 MP is 832 MB; on packed Bayer (3.25 MP) it is 208 MB [E].

So: under 10 GMACs/MP is comfortable, 10-40 is borderline, over 100 is out.

## 3. Ranked table

Ranked by expected value for this device. "MP" means sensor megapixels. Feasibility is for 13 MP.

| # | Method | Year | Improves | Reported gain | Cost | Weights, licence | Feasible on RK3399 |
|---|---|---|---|---|---|---|---|
| 1 | Motion metering and blur-limited exposure (Night Sight, Liba et al.) | 2019 | Noise vs blur trade at capture | Exposure = allowed blur / predicted motion; 333 ms cap hand-held, 1 s stabilized; 6-13 frames, ~6 s capture; flow estimate 33 ms [V] https://ar5iv.labs.arxiv.org/html/1910.11336 | Negligible | No code; paper is enough | Yes |
| 2 | Bracketing: a few long frames in the burst (HDR+ with Bracketing) | 2021 | Shadow SNR where read noise dominates | Matching one long exposure split in 12 needs 144 short frames; Night Sight went from 15 short to 12 short + 3 long; no dB figures given [V] https://research.google/blog/hdr-with-bracketing-on-pixel-phones/ | Merge must compare frames with different noise and blur | No code | Yes |
| 3 | More, darker frames and mild tone mapping (Adobe Indigo) | 2025 | Highlights, shadow noise, natural look | Up to 32 frames, stronger underexposure, "minimal smoothing", "only mild tone mapping"; SDR base + gain map output [V] https://research.adobe.com/articles/indigo/indigo.html | Same as ours | Closed | Yes (we already merge 8-32) |
| 4 | Small raw denoiser with k-sigma transform (PMRID) | 2020 | Residual noise after merge; motion regions that fall back to one frame | 39.76 dB at 3.6 GMACs/MP vs 39.49 dB for a 1 TMAC/MP U-Net, on their OPPO Reno 10x (IMX586) set; wrong noise parameters (x0.5) cost 2.9 dB [V] https://ar5iv.labs.arxiv.org/html/2010.06935 | 3.6 GMACs/MP; 70.7 ms/MP on Snapdragon 855 GPU [V] | In repo, 4 MB, PyTorch and MegEngine; Apache-2.0 [V] https://github.com/MegEngine/PMRID | Yes: 47 GMACs, 3-7 s CPU [E] |
| 5 | Spatial denoise driven by the merge's own weight map (Night Sight) | 2019 | Noise where merge rejected frames | Qualitative only [V, Liba] | Negligible | No code | Yes |
| 6 | Night tone and colour rules (Night Sight) | 2019 | "Looks like night, not like a noisy day" | Shadow gain up to ~1 stop (2.2x) near 0.1 lux, none above 200 lux; highlights get up to 20 % of that; saturation +20 % max; vignette below 5 lux [V, Liba] | Negligible | No code | Yes |
| 7 | Learned AWB for low light (FFCC with anisotropic error) | 2017/2019 | Colour casts at night | Mean angular error 1.377 to 1.312 on 5,000 expert-tagged images [V, Liba] | Milliseconds [R] | FFCC code: github.com/google/ffcc, Apache-2.0 [R]; trained on other sensors | Yes, but needs our own tagged data |
| 8 | Polyblur (mild blur removal) | 2021 | Residual hand-shake and lens softness | No PSNR in the summary read; 42 ms/MP on a mid-range phone CPU [V] https://arxiv.org/abs/2012.09322 | ~0.5-2 s for 13 MP [E] | No official code [R] | Yes |
| 9 | Self-calibrated noise synthesis, dark-frame sampling (ELD, PMN, LED; AIM 2025 raw denoising) | 2020-2025 | Makes any denoiser match the sensor | AIM 2025: "biggest benefits in data synthesis and training strategies"; noise model choice moved PSNR by up to ~1.4 dB for one team; winners 41.9 dB under 150 GMACs per 1 MP [V] https://arxiv.org/html/2510.06601v1 | Training-time only | ELD MIT [V]; LED CC BY-NC 4.0 [V] https://github.com/Srameo/LED | Yes (off-device training) |
| 10 | NAFNet width 32 | 2022 | Single-image denoise | SIDD 39.97 dB [V] https://github.com/megvii-research/NAFNet | ~16 GMACs per 256x256 [R], ~250 GMACs/MP [E] | Public, MIT [V] | No at full res: 3,200 GMACs, 3.5-8 min [E]. On packed Bayer after retraining: ~800 GMACs, 1-2 min [E] |
| 11 | AIM 2025 raw-denoise class (slimmed NAFNet, FrENet) | 2025 | Camera-agnostic raw denoise | 41-42 dB on 4 Sony/Canon cameras, 67-143 GMACs per 1 MP [V, AIM report] | ~70-140 GMACs/MP | Per team, mostly unreleased [E] | No: 900-1,900 GMACs, 1-4 min [E] |
| 12 | Handheld SR / HDR+ reference implementations | 2019-2023 | Cross-check of our merge | Wronski: ~100 ms per 12 MP frame on a phone GPU [R] | n/a | github.com/Jamy-L/Handheld-Multi-Frame-Super-Resolution MIT [V]; timothybrooks/hdr-plus MIT [V] | Already have equivalents |
| 13 | MicroISP, PyNET-V2 Mobile (learned ISP) | 2022 | Replaces the whole ISP | MicroISP ~23.9 dB, PyNET-V2 24.72 dB on Fuji UltraISP; MicroISP 32 MP under 500 ms on phone GPUs [V] https://arxiv.org/abs/2211.06770 , https://arxiv.org/abs/2211.06263 | Tiny | PyNET CC BY-NC-SA [V]; MicroISP no licence file [V] | Fast enough, but pointless: it learns another camera's look from one frame |
| 14 | NAFNet width 64, Restormer, SCUNet | 2021-2022 | Single-image denoise | SIDD 40.30 / 40.02 dB; 65 / 140 GMACs per 256x256 [V] https://arxiv.org/pdf/2204.04676 | 990 / 2,140 GMACs/MP [E] | NAFNet MIT, Restormer MIT, SCUNet Apache-2.0 [V] | No: 14-30 min and 31-66 min [E] |
| 15 | NTIRE 2025 Efficient Burst HDR entries | 2025 | Learned bracketed raw fusion | 43.22 dB winner at 3.97 TFLOPs for 768x1536; smallest useful entry 40.64 dB at 0.288 TFLOPs; **synthetic data** [V] https://arxiv.org/html/2505.12089v1 | ~120-1,700 GMACs/MP [E] | Baseline only, no licence [V] | No: 2-50 min [E] |
| 16 | Burstormer, BIPNet, BSRT, QMambaBSR, FBANet | 2022-2025 | Learned burst SR, denoise, low light | SyntheticBurst 42.83 dB vs BIPNet 41.93; real BurstSR 48.82 vs 48.49; colour burst denoise 37.59 vs 36.72 [V] https://arxiv.org/pdf/2304.01194 . QMambaBSR +0.29 dB over that [V] https://arxiv.org/html/2408.08665v2 | Burstormer 55 ms for a 14-frame 48x48 burst on a desktop GPU [V]; ~10,000 GMACs/MP [E, from a figure axis] | Burstormer MIT, BSRT MIT, BIPNet none [V] | No: hours [E] |
| 17 | Multi-frame raw video denoisers (AIM 2025) | 2025 | Learned temporal fusion | Multi-frame beats single-frame by over 3 dB at 1 lx, 1/120 s; equal at 10 lx, 1/24 s; noisy input 36.06 dB, best 48.32 dB [V] https://arxiv.org/html/2508.16830v1 | Not reported | Unreleased [E] | Unknown, likely no |
| 18 | Diffusion ISP (DarkDiff, Apple and Purdue) and other diffusion restoration | 2025 | Perceptual quality in extreme low light | Perceptual metrics on SID, ELD, LRD; no shipping product claimed [V] https://arxiv.org/abs/2505.23743 | Stable Diffusion backbone: ~400 GMACs per step per 512x512 [R/E], 50 tiles for 13 MP | Not checked | No: hours, and it invents detail |
| 19 | sRGB low-light enhancement (Retinexformer, CIDNet, NTIRE LLIE) | 2023-2025 | Brightening 8-bit images | NTIRE 2025 LLIE top entries around 23.4-23.5 dB [V] https://arxiv.org/html/2510.13670v1 | Varies | MIT [V] | Irrelevant: we have linear raw |

## 4. Why most benchmark numbers do not transfer

- **SyntheticBurst** is made by warping and re-mosaicking sRGB images. Real hand-held bursts have rolling shutter, parallax and moving objects. The gains between successive methods are 0.2-0.9 dB [V].
- **BurstSR (real)** is one phone (Samsung S8) against a DSLR, with misaligned ground truth [R]. On the real RealBSR set the gap between methods is about 0.2-0.3 dB [V, QMambaBSR].
- **NTIRE 2025 burst HDR** is fully synthetic, including the noise and motion blur [V].
- **SIDD** covers five old phones. PMRID's own ablation shows a model fed noise parameters off by 2x loses 2.9 dB, and single-ISO models lose up to 4 dB [V]. A pretrained denoiser on IMX258 without our noise parameters is therefore an unknown.
- **AIM 2025 raw denoising** is the best evidence on cross-sensor behaviour: all top teams used almost the same network, and the differences came from noise synthesis and data [V]. One team reported that miscalibrated parameters break transform-based methods [V].
- **AIM 2025 raw video** shows that at 10 lx the single-frame and multi-frame networks are equal, and the multi-frame advantage only appears at 1 lx with short exposures [V]. That supports "more light and more frames first, network second".
- **Vendor practice.** I found detailed public descriptions only from Google (2016-2021) and Adobe (2025). Apple's DarkDiff is research with no product claim [V]. I found no comparable Samsung publication; that is an absence in my search, not a finding.

## 5. What to try first

### (a) Classical changes to our pipeline

**A1. Motion-metered exposure with long frames in the burst.**

- Why: the phone has no optical stabilisation and a 1.12 um pixel, so deep shadows are read-noise limited. Google's argument is that N short frames never catch up with one long frame in that regime [V].
- Do: estimate motion from viewfinder frames and the gyroscope, set exposure = allowed blur / predicted motion (Liba), pick the sharpest short frame as reference, and add 2-3 frames at 2-4x the exposure when motion allows.
- Experiment: from our measured noise model, compute at which scene level the per-frame signal variance falls below the read variance. Then shoot the same 1-5 lux scene three ways at equal total time: 32 short, 8 long, 12 short + 3 long. Hand-held, 20 repeats.
- Proves it: shadow SNR on a grey patch up by 1.5x or more with no loss on a resolution chart.
- Kills it: merge rejects more than half of the long frames hand-held, or read noise at our working gain is already below shot noise.

**A2. Dark-frame and black-level calibration per gain and temperature, and noise-map-driven spatial denoise.**

- Why: purple or green shadows and row banding are the most "2017" artefacts, and they come from black-level and fixed-pattern error, not from random noise. AIM 2025 teams gained by sampling real dark frames [V].
- Do: 50 dark frames per gain step, subtract the mean pattern, fit row noise. Pass the merge's effective frame count per tile to the spatial denoiser, as Night Sight does [V].
- Experiment: 300-frame dark merge before and after. Measure residual row and column structure and shadow chroma bias.
- Kills it: residual pattern already below 0.1 of the per-frame read noise.

**A3. Night tone and colour rules, plus gain-map HDR output.**

- Why: Indigo and Night Sight both hold back on shadow lifting [V]. Over-lifted shadows expose noise that no denoiser hides.
- Do: lux-dependent shadow gain capped at about one stop, saturation up to +20 %, vignette in very low light; write an SDR JPEG with a gain map.
- Experiment: blind A/B of 30 night scenes, current tone map against the capped one, same merged raw.
- Kills it: viewers prefer the current rendering in more than half the pairs.

**A4. Polyblur-style mild deblur after merge** (lower priority).

- Experiment: 50 hand-held shots at 1/10 s; chart MTF50 before and after; check noise amplification in flat areas.
- Kills it: MTF50 gain under 10 % or visible ringing.

### (b) Small networks

**B1. PMRID with our own noise parameters, off the shelf.** One or two days.

- Do: plug our calibrated k and sigma into the k-sigma transform and run the published 4 MB PyTorch weights on single IMX258 raw frames on a desktop.
- Experiment: ground truth = our 100-300 frame tripod merges. Compare single frame + PMRID against our classical single-frame denoise and against 2, 4, 8 merged frames.
- Proves it: equivalent to 4 or more merged frames, or 1 dB or more over the classical denoiser at gain 16 and above, without invented texture on a text chart.
- Kills it: under 0.5 dB, or colour blotches caused by the IMX586 training set. If killed, go to B2 before giving up on networks.

**B2. The same architecture trained for the merged image, on our own bursts.**

- Why: this removes the sensor gap entirely, and our astro mode already produces the ground truth. Input: merged image plus the per-pixel variance map from the merge. Budget 5-15 GMACs/MP so it runs in 10-30 s [E].
- Data: static tripod scenes at 5-6 gain steps, 300 frames each; inputs are 4, 8, 16, 32-frame merges of subsets; targets are the full merge. Add Noise2Noise pairs from disjoint halves of hand-held bursts.
- Experiment: held-out scenes and held-out gain steps; PSNR against the 300-frame merge, and blind A/B on hand-held shots with motion.
- Proves it: 1 dB or more over A2's classical denoise at equal effective frame count, and preference in blind A/B.
- Kills it: gain disappears on hand-held motion regions, or the 13 MP run exceeds 40 s on the phone.

**B3. On-device runtime check**, before investing in B2.

- Do: export PMRID to ncnn, run 512x512 tiles on the A72 pair; run `clinfo` and a compute-shader 3x3 convolution on the T860.
- Proves it: 13 MP in under 10 s on CPU, or GPU at 2x CPU.
- Kills the GPU path: under 1x CPU or unstable.

## 6. Not recommended now

- Burst transformers and NTIRE burst entries: hours per photo [E], gains shown only on synthetic or single-sensor data.
- Diffusion: hours per photo [E] and generated detail, against the stated aim of real detail.
- Learned whole-ISP networks: they reproduce a target camera from one frame and discard our merge.
- sRGB low-light enhancers: they solve a problem we do not have.

## 7. Gaps in this survey

- Burstormer's absolute FLOPs were read off a figure axis, so its cost is an order-of-magnitude estimate.
- NAFNet-32 MACs, FFCC licence, Polyblur code status, Wronski runtime and BurstSR details are recalled, not re-fetched.
- Weights and licences of AIM 2025 entries and DarkDiff were not checked.
- NTIRE 2024 reports and NTIRE 2025 raw restoration (blur + noise, 2x raw SR; efficient track capped at 200K parameters, 42.12 dB [V] https://arxiv.org/html/2506.02197v1) were only skimmed.
- No IMX258 read-noise figures were found; A1 depends on our own measurement.
