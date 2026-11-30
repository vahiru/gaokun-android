/* SPDX-License-Identifier: Apache-2.0 */
/*
 * gaokun3相机HAL：自动对焦（对比度检测CDAF，全尺寸模式下辅以相位检测PDAF）。
 *
 * - 信号：VCM为独立V4L2子设备（dw9714），由HAL直接控制。清晰度分数取AF区域亮度梯度能量或
 *   libcamera从IFE统计输出的FocusFoM（见onFrame()）；全尺寸模式下结合后摄RAW PD像素计算相位错位。
 * - 曝光不变性：梯度能量除以亮度均值平方，避免AGC调整曝光与增益时误导搜索方向。
 * - 确定性扫描：按kCoarseStep粗扫搜索范围后在峰值附近按kFineStep细扫（避免局部爬山算法陷入
 *   错误一侧）。每个采样点的位置与分数均记录日志以便标定排障。
 *
 * Search range and order: the sweep covers kLensLow..kLensHigh, not the whole
 * travel. Below about 100 the lens does not move at all (it rests on its stop:
 * identical frames at 0 and 100), and the ends are where it audibly hits the
 * stops. The sweep starts from the end nearer the lens and stops early once
 * the score has fallen well below the best sweep point (the sample where the
 * search started does not count: it says nothing about the side the sweep has
 * not reached), so a scene in focus near the lens costs a few points, not the
 * whole range. Moves longer than kMaxJump go in steps, one per frame, rather
 * than in one jump. A parabola through the best point and its neighbours
 * kFineStep away gives the final position; while a fine point wins, the sweep
 * goes on outward in kFineStep steps (within the range and kMaxMoves) until its
 * outer neighbour has been sampled.
 *
 * AF region: one region (ANDROID_CONTROL_AF_REGIONS, rear camera only). Its
 * sharpness replaces that of the central 70% of the frame; a new region starts
 * a new search.
 *
 * Phase detection: with the full-size RAW frame (full-size sensor mode only,
 * see PhaseDetect.h) a search first moves straight to where the PD disparity
 * points and measures again after each move; it ends when the disparity is
 * below kPdDone. The first move uses the layout's codesPerUnit (PhaseDetect.h)
 * lens codes per unit of disparity, later ones the slope between the last two
 * measurements (secant):
 * the codes per unit change along the travel (the lens moves less per code
 * below the focus of a 30-50 cm target) and with the scene. It falls back to
 * the contrast sweep, from where the lens is, when the disparity is not
 * trustworthy (featureless scene), the target is outside the sweep range, or
 * it does not settle within kPdMaxSteps moves. In the continuous modes a
 * disparity that moved more than kPdRescan away from the one measured where
 * the last search left the lens (pdRef_) also starts a new search, unless
 * phase is not trusted there: that search fell back for one of those three
 * reasons (running out of RAW frames, e.g. in a binned configuration, does not
 * count), its contrast peak ended more than two fine steps from the phase
 * result, or no reading brackets the final position.
 */
#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

#include <system/camera_metadata.h>

#include "Lens.h"
#include "PhaseDetect.h"

namespace gaokun3 {

class AutoFocus {
public:
	void attach(Lens *lens);

	/* 马达可用即存在节点且可写；不可用时对焦相关元数据按定焦上报。 */
	bool ready() const;

	/* 来自捕获请求的粘滞设置（ANDROID_CONTROL_AF_MODE_*），请求缺省时沿用上次值。 */
	void setMode(uint8_t androidAfMode);
	/* ANDROID_CONTROL_AF_TRIGGER_*；START启动单次对焦或锁定，CANCEL取消锁定。 */
	void trigger(uint8_t androidAfTrigger);

	/*
	 * 输入一帧NV12的Y平面（w×h，行宽stride字节）推进对焦状态机。
	 * - sceneStable：由会话提供的AE稳定标志；AGC收敛期间画面对比度剧烈漂移，必须跳过不稳定帧。
	 * - 分数来源：低增益用AF区域亮度梯度能量（gradientEnergy()），高增益（≥kFoMGainOn，回落至
	 *   ≤kFoMGainOff切回）且具备IFE统计时改用hwScore（FocusFoM）。亮处文字场景梯度能量对离焦更敏感，
	 *   暗处高增益下FocusFoM抗噪更稳。两类分数量纲不同，连续kHwSourceFrames帧变更后才切换并重搜；
	 *   可对焦判据为峰值至少达到最低采样点（不低于kHwFloor）的kHwMinRise倍。
	 * - view：pixels对应的全视场比例区域（x0, y0, x1, y1；nullptr表示全视场）。IFE变焦时将全视场
	 *   AF区域换算至当前画面；相位（RAW）与FocusFoM始终基于全视场，不受影响。
	 */
	void onFrame(const uint8_t *pixels, int w, int h, int stride, bool sceneStable,
		     const RawFrame *raw = nullptr, double hwScore = -1.0, double gain = 1.0,
		     const float *view = nullptr);

	/* AF region as fractions of the frame (x0, y0, x1, y1), or none: the
	 * central 70%. A change starts a new search. */
	void setRegion(float x0, float y0, float x1, float y1);
	/* 请求未指定AF区域时，取画面可见区域（比例坐标x0, y0, x1, y1）中心70%。 */
	void clearRegion(float x0 = 0.0f, float y0 = 0.0f, float x1 = 1.0f, float y1 = 1.0f);
	/* 手动对焦（AF_MODE_OFF）：将镜头分步移动至指定屈光度（刻度同focusDistance()）。 */
	void setManualFocus(float diopters);
	/* 获取当前AF区域（全视场比例坐标x0, y0, x1, y1）。 */
	void region(float out[4]) const;

	/* 结果元数据查询。 */
	uint8_t afState() const;
	/*
	 * Whether the RAW frame that comes with the frame about to be passed to
	 * onFrame() may be used for phase: while scanning or while a continuous
	 * mode is unlocked. A superset of the frames onFrame() measures (not settle
	 * or move frames); Session maps the RAW buffer only then.
	 */
	bool wantsRaw() const;
	/* The PD layout when this stream configuration delivers RAW frames for
	 * phase, else nullptr. */
	void setPhaseLayout(const PdLayout *layout);
	uint8_t lensState() const;
	float focusDistance() const;      /* 屈光度（1/m），UNCALIBRATED标称值 */

private:
	enum class Mode : uint8_t {
		Off = 0,
		Auto,
		ContinuousPicture,
		ContinuousVideo,
	};

	bool shouldScan() const;          /* 当前模式下是否应运行搜索 */
	void startScan();
	/* byPhase为true表示由相位错位收敛触发（隐含场景具备足够纹理）。 */
	void finishScan(bool byPhase = false);
	/* 判断最高分是否表明当前场景可对焦。 */
	bool focusable(double best) const;
	bool apply(int pos);              /* 写入马达位置并置justMoved_；失败返回false */
	bool moveTo(int pos);             /* apply() in steps of at most kMaxJump */
	/* tap: the app's own region (a tap), not the default one */
	void regionChanged(bool tap);
	void applyRegion(float x0, float y0, float x1, float y1, bool tap);

	/* viewW为当前画面占全视场宽度比例（IFE变焦时<1），差分步长按全视场等效宽度计算 */
	static double gradientEnergy(const uint8_t *y, int w, int h, int stride,
				     const float region[4], double viewW = 1.0);
	void buildSweep();

	/*
	 * 扫描范围与步长（马达码值）。后摄dw9714在0–128受弹簧预压影响镜头不移动，
	 * 从128起扫以避开无效死区与端点止位撞击。
	 */
	static constexpr int kLensLow = 128;
	static constexpr int kLensHigh = 900;
	static constexpr int kCoarseStep = 100;
	static constexpr int kFineStep = 25;
	static constexpr int kMaxJump = 150;
	/* Coarse sweep stops early after kDropPoints points below kDropRatio of the peak. */
	static constexpr double kDropRatio = 0.75;
	static constexpr int kDropPoints = 2;
	static constexpr int kMaxMoves = 24;        /* 单次搜索最大移动次数上限 */
	/*
	 * Phase detection. On a textured target at 30-50 cm the ov13b10's disparity
	 * is zero at the contrast peak, about 300 codes per unit above it and about
	 * 650 below it, and saturates (keeping its sign) more than ~200 codes away;
	 * a phase search measured 660-870 codes per unit around 225-511. The
	 * s5k3l6's is linear from code 150 to 700. The first step uses the layout's
	 * codesPerUnit, 300 for the ov13b10 (short of the target rather than past
	 * it) and 255 for the s5k3l6; later steps use the measured slope when the
	 * disparity changed by at least kPdSecantMinDelta; a slope outside
	 * kPdMinCodesPerUnit..kPdMaxCodesPerUnit (saturated disparity, noise) is
	 * ignored and the previous gain kept.
	 */
	static constexpr double kPdMinCodesPerUnit = 150.0;
	static constexpr double kPdMaxCodesPerUnit = 1500.0;
	static constexpr double kPdSecantMinDelta = 0.05;
	static constexpr double kPdMinConfidence = 0.5;
	static constexpr double kPdDone = 0.06;     /* about 20-40 codes */
	static constexpr double kPdRescan = 0.15;   /* about 45-100 codes */
	static constexpr int kPdMaxSteps = 4;
	/*
	 * 混合对焦精调：相位容差kPdDone约对应20–40码，文字场景偏离20码清晰度即显著下降，
	 * 因此在相位结果±kFineStep处采点精调（三点相对涨幅不足kPdConfirmRise时视为无纹理，
	 * 仅做三点抛物线微调）。连续模式重搜若相位在原位即判定合焦则不移动镜头。
	 */
	static constexpr double kPdConfirmRise = 1.04;
	/*
	 * 硬件分数可对焦判据：峰值须达最低采样点的kHwMinRise倍。无纹理噪声比值约1.02–1.1，
	 * 弱纹理白墙约1.23–1.36，常规场景2.4以上，取1.15区分噪声与弱纹理。
	 */
	static constexpr double kHwMinRise = 1.15;
	/*
	 * 硬件分数绝对下限：防止全零曲线误判合焦，并作为连续模式重扫的绝对变化下限
	 * （常规噪声底36–280远高于此，仅在过曝或统计缺失时生效）。
	 */
	static constexpr double kHwFloor = 10.0;
	/* 连续kHwSourceFrames帧变更分数来源后才切换。 */
	static constexpr int kHwSourceFrames = 3;
	/*
	 * FocusFoM与梯度能量切换的模拟增益滞回阈值：仅暗光（约ISO 1000以上）启用FocusFoM，
	 * 避免室内常规光照下频繁往复切换触发重搜。
	 */
	static constexpr double kFoMGainOn = 10.0;
	static constexpr double kFoMGainOff = 6.0;
	/* gradientEnergy()在AF区域内最大采样点数（全尺寸画面耗时<1ms） */
	static constexpr long kGradSamples = 100000;
	/* 连续模式重扫条件：相对基准分数变化超过30%且不小于kHwFloor，持续kRescanFrames帧。 */
	static constexpr double kRescanRel = 0.30;
	static constexpr int kRescanFrames = 4;
	/*
	 * Requests after a START in a continuous mode within which a switch to AUTO
	 * keeps that search (setMode()), and after a tap's region change within
	 * which a CONTINUOUS_VIDEO START lets that scan finish (trigger()). CameraX
	 * switches to AUTO in the next request; a repeating request queued in between
	 * must not drop the tap.
	 */
	static constexpr int kStartCarryRequests = 3;
	static constexpr float kMinFocusDiopters = 10.0f;  /* 与Metadata.cpp声明一致 */
	/* 流水线稳定帧数：写入马达后管线内仍有3–4帧旧位置曝光，需跳过kSettleFrames帧再采样。 */
	static constexpr int kSettleFrames = 4;

	Lens *lens_ = nullptr;

	mutable std::mutex m_;
	Mode mode_ = Mode::Off;
	bool triggered_ = false;

	bool scanning_ = false;
	bool converged_ = false;
	/* 确定性探测点序列（粗扫最多9点后在峰值两侧细扫）与当前游标。 */
	std::vector<int> sweep_;
	int sweepIdx_ = 0;
	bool fineDone_ = false;
	int drops_ = 0;                  /* sweep points in a row below kDropRatio of coarseBest_ */
	double coarseBest_ = 0.0;        /* best score among this sweep's points */
	bool regionScan_ = false;        /* this scan was started by the app's new AF region */
	int regionAge_ = 99;             /* setMode() calls since that region change */
	int startAge_ = 99;              /* setMode() calls since a START in a continuous mode */
	std::map<int, double> samples_;  /* this search's (position, score) samples */
	bool phaseMode_ = false;         /* this search follows the PD disparity */
	const PdLayout *pdLayout_ = nullptr; /* RAW frames for phase come with this layout (setPhaseLayout) */
	int noRaw_ = 0;                  /* phase-search frames in a row without their RAW frame */
	int pdSteps_ = 0;
	int pdOff_ = 0;                  /* frames in a row with the disparity above kPdRescan */
	double pdGain_ = 0.0;            /* lens codes per unit of disparity, this search */
	int pdLastPos_ = -1;             /* last phase measurement: lens position, disparity */
	double pdLastD_ = 0.0;
	bool pdRescanOk_ = true;         /* the last phase search settled: trust it for rescans */
	/*
	 * 收敛位置的相位错位基准：对比度精调可能停在偏离相位零点几十码的对比度峰上，
	 * 连续模式相位重扫须相对pdRef_而非0比较，避免在峰位反复触发重扫。
	 * 基准取自本次搜索各采样点记下的可信错位pdAt_（在finishScan()中对最终位置插值，
	 * 避免收敛后再测量时被已变化的画面污染）；无可用读数时禁用本次相位重扫（pdRescanOk_=false）。
	 */
	double pdRef_ = 0.0;
	std::map<int, double> pdAt_;     /* 本次搜索在各采样位置测得的可信相位错位 */
	/*
	 * 打分画面对应的全视场比例区域（IFE变焦时变化）：视场改变后跳过viewSettle_帧，
	 * 若搜索进行中则在稳定后按viewRestart_重新搜索。
	 */
	float lastView_[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
	int viewSettle_ = 0;
	bool viewRestart_ = false;
	/*
	 * 本次搜索因变焦或分数来源变化而中途重启：不走连续重扫的原位免精调捷径，照常精调。
	 * startScan()时清零。
	 */
	bool restarted_ = false;
	/* 搜索期间推迟生效的默认AF区域（随变焦更新），重启搜索前应用 */
	float pendingDefault_[4] = {};
	bool hasPendingDefault_ = false;
	static constexpr float kViewEps = 0.005f;
	static constexpr int kViewSettleFrames = 2;
	bool pdConfirm_ = false;         /* 正在用对比度精调确认相位结果 */
	int pdDonePos_ = -1;             /* 相位判定合焦的位置，-1表示无 */
	int moveTarget_ = -1;            /* where a stepped move is heading, -1 = none */
	int manualPos_ = -1;             /* AF_MODE_OFF时目标镜头位置，-1表示无 */
	int scoreSource_ = 0;            /* 0未定，1为FocusFoM，2为梯度能量 */
	bool highGain_ = false;          /* 高增益标志：有FocusFoM时优先使用 */
	int otherSource_ = 0;            /* 连续收到另一种分数来源的帧数 */
	/* AF region in fractions of the frame; default the central 70%. */
	float region_[4] = { 0.15f, 0.15f, 0.85f, 0.85f };
	bool defaultRegion_ = true;      /* region_为默认区域而非应用指定区域 */
	/* 调试属性debug.gaokun3.camera.af.hold用于将马达固定在指定位置以离线标定对焦曲线，
	 * 置-1或空串恢复正常AF（见AutoFocus.cpp）。 */
	bool hold_ = false;
	int holdPos_ = -1;
	int stableSeen_ = 0;
	int settle_ = 0;                 /* 距离可采信清晰度分数还需等待的帧数 */
	int moves_ = 0;
	double bestScore_ = 0.0;
	int bestPos_ = 0;
	double refScore_ = -1.0;         /* 收敛后首帧稳定画面分数，<0表示尚未采样 */
	bool justMoved_ = false;
	int stable_ = 0;
	uint8_t lensState_ = ANDROID_LENS_STATE_STATIONARY;
};

} /* namespace gaokun3 */
