/* SPDX-License-Identifier: Apache-2.0 */
/*
 * gaokun3相机HAL服务入口。
 * 服务注册遵循AOSP参考实现（hardware/interfaces/camera/provider/default/external-service.cpp）：
 * 服务名为<ICameraProvider::descriptor> + "/" + 实例名。
 */
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <log/log.h>

#include "Provider.h"

int main()
{
	ALOGI("gaokun3 相机 HAL 启动中");

	/* 相机HAL的binder并发不高，但帧回调会占用线程池线程。 */
	ABinderProcess_setThreadPoolMaxThreadCount(6);

	auto provider = ndk::SharedRefBase::make<gaokun3::Provider>();
	if (!provider->init()) {
		/* 以非零状态退出而不注册空provider：注册空列表会让框架仅报告无相机，
		 * 掩盖camss未探测或DTB不匹配等真实故障；由init重启并在日志中保留错误记录。 */
		ALOGE("Provider::init 失败 —— 不注册服务。"
		      "检查 camss 是否 probe（/dev/media*）以及是否用了带相机的 dtb");
		return 1;
	}

	const std::string name = std::string(gaokun3::Provider::descriptor) + "/" +
				 gaokun3::kInstance;
	binder_exception_t ret = AServiceManager_addService(provider->asBinder().get(),
							    name.c_str());
	if (ret != EX_NONE) {
		ALOGE("注册 %s 失败: %d", name.c_str(), ret);
		return 1;
	}
	ALOGI("已注册 %s", name.c_str());

	ABinderProcess_joinThreadPool();
	return 1;   /* joinThreadPool正常不会返回 */
}
