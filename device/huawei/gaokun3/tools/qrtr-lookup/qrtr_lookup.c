/*
 * gaokun3-qrtr-lookup：枚举QRTR总线上注册的服务。
 *
 * AOSP不提供QRTR用户态工具，本工具用于核验SLPI的SSC服务（400）等是否已注册。
 * 常量均取自bionic UAPI头文件（sys/socket.h与linux/qrtr.h）。
 *
 * 用法：
 *   gaokun3-qrtr-lookup          列出全部服务
 *   gaokun3-qrtr-lookup 400      仅查询传感器服务
 * 退出码：0表示至少找到一个服务，2表示未找到服务。
 * 协议背景参见docs/dev/sensors-ssc-protocol.md。
 */
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/socket.h>
#include <linux/qrtr.h>

int main(int argc, char **argv)
{
	unsigned int want = (argc > 1) ? (unsigned int)strtoul(argv[1], NULL, 0) : 0;
	struct sockaddr_qrtr sq;
	struct qrtr_ctrl_pkt pkt;
	socklen_t slen = sizeof(sq);
	int fd, found = 0;

	fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
	if (fd < 0) {
		fprintf(stderr, "socket(AF_QIPCRTR): %s\n"
				"（内核缺 CONFIG_QRTR 时会是 EAFNOSUPPORT）\n",
			strerror(errno));
		return 1;
	}

	/* 控制包须发送至本节点控制端口，先经getsockname获取本节点号。 */
	if (getsockname(fd, (struct sockaddr *)&sq, &slen) < 0) {
		fprintf(stderr, "getsockname: %s\n", strerror(errno));
		close(fd);
		return 1;
	}
	printf("本地 QRTR 节点 = %u\n", sq.sq_node);

	memset(&pkt, 0, sizeof(pkt));
	pkt.cmd = QRTR_TYPE_NEW_LOOKUP;
	pkt.server.service = want;      /* 0表示不过滤 */
	pkt.server.instance = 0;

	sq.sq_port = QRTR_PORT_CTRL;
	if (sendto(fd, &pkt, sizeof(pkt), 0,
		   (struct sockaddr *)&sq, sizeof(sq)) < 0) {
		fprintf(stderr, "sendto(NEW_LOOKUP): %s\n", strerror(errno));
		close(fd);
		return 1;
	}

	printf("%-8s %-9s %-5s %-6s\n", "service", "instance", "node", "port");
	for (;;) {
		struct pollfd p;
		p.fd = fd;
		p.events = POLLIN;
		p.revents = 0;
		/* 服务表为空时内核可能不发送全零终止包，故须以poll超时收尾。 */
		if (poll(&p, 1, 1500) <= 0)
			break;
		if (recv(fd, &pkt, sizeof(pkt), 0) < (ssize_t)sizeof(pkt))
			continue;
		if (pkt.cmd != QRTR_TYPE_NEW_SERVER)
			continue;
		if (!pkt.server.service && !pkt.server.instance &&
		    !pkt.server.node && !pkt.server.port)
			break;                  /* 全零包为终止标记 */
		printf("%-8u %-9u %-5u %-6u\n",
		       pkt.server.service, pkt.server.instance,
		       pkt.server.node, pkt.server.port);
		found++;
	}
	printf("--- 共 %d 个服务\n", found);
	close(fd);
	return found ? 0 : 2;
}
