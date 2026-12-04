package fetcher

import (
	"net"
	"testing"
)

// 旧测试使用 httptest 本地服务器，默认允许私网；生产 proxy 会在启动时覆盖。
func init() { SetAllowPrivate(true) }

func TestPrivateIPDetection(t *testing.T) {
	private := []string{"127.0.0.1", "10.1.2.3", "172.16.0.1", "192.168.1.3", "169.254.1.1", "::1", "fc00::1", "fe80::1"}
	for _, raw := range private {
		if !isPrivateIP(net.ParseIP(raw)) {
			t.Fatalf("%s should be private", raw)
		}
	}
	public := []string{"1.1.1.1", "8.8.8.8", "2001:4860:4860::8888"}
	for _, raw := range public {
		if isPrivateIP(net.ParseIP(raw)) {
			t.Fatalf("%s should be public", raw)
		}
	}
}
