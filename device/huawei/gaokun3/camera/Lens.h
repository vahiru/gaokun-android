/* SPDX-License-Identifier: Apache-2.0 */
/*
 * gaokun3相机HAL：后摄VCM（对焦马达）直驱。
 *
 * libcamera的LensPosition控制目前未在管线或IPA中实现，因此HAL直接打开内核暴露的
 * V4L2子设备（/sys/class/video4linux/v4l-subdevN/name为"dw9714 1-000c"），通过
 * VIDIOC_S_CTRL写入V4L2_CID_FOCUS_ABSOLUTE。SELinux由hal_camera域放行video_device
 * 读写，节点权限来自ueventd.rc（/dev/v4l-subdev* 0660 root camera）。
 *
 * 硬件与驱动约束：
 * - 子设备编号随启动探测顺序变化，必须按name属性查找，不可硬编码。
 * - dw9714在open时通过pm_runtime_resume_and_get上电、close时通过pm_runtime_put断电；
 *   驱动无s_stream实现，持有fd即维持供电，不可调用VIDIOC_STREAMON。
 * - 驱动无g_volatile_ctrl且VCM不支持位置回读，VIDIOC_G_CTRL仅返回框架缓存的最后写入值。
 */
#pragma once

#include <string>

namespace gaokun3 {

class Lens {
public:
	/* 仅查找子设备节点（不打开设备、不触发上电），供Device::init()检测是否存在VCM。 */
	static std::string findNode();

	/* 打开子设备（同时上电）并查询控件范围；center=true时将镜头移至行程中点，
	 * 标定工具传false以保持原位置。 */
	bool open(bool center = true);
	void close();

	bool setPosition(int pos);
	int position() const { return pos_; }
	/* 读取VIDIOC_G_CTRL缓存值（非物理回读，见文件头）；失败返回-1。 */
	int readControl() const;
	int minPos() const { return min_; }
	int maxPos() const { return max_; }
	bool ready() const { return fd_ >= 0; }
	const std::string &node() const { return node_; }

	/* 连续写入失败达上限后停用，避免故障马达拖慢逐帧完成路径。 */
	bool usable() const { return fd_ >= 0 && errors_ < kMaxErrors; }

private:
	static constexpr int kMaxErrors = 5;

	int fd_ = -1;
	std::string node_;
	int min_ = 0, max_ = 1023, step_ = 1;
	int pos_ = 0;
	int errors_ = 0;
};

} /* namespace gaokun3 */
