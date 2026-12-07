package quote

// 腾讯行情解析测试：覆盖 A 股/港股/美股、GBK 解码、非法条目跳过、缺失编号，
// 以及校验接口对“未找到”和“上游失败”的区分。

import (
	"context"
	"errors"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"golang.org/x/text/encoding/simplifiedchinese"
)

// encodeGBK 模拟数据源的 GBK 响应，避免测试依赖真实网络。
func encodeGBK(t *testing.T, text string) []byte {
	t.Helper()
	body, err := simplifiedchinese.GBK.NewEncoder().Bytes([]byte(text))
	if err != nil {
		t.Fatalf("encode gbk: %v", err)
	}
	return body
}

// quoteLine 生成一行行情；只填解析用到的名称和涨跌幅字段。
func quoteLine(code, name, pct string) string {
	fields := make([]string, 40)
	fields[1] = name
	fields[32] = pct
	return "v_" + code + "=\"" + strings.Join(fields, "~") + "\";"
}

func TestTencentFetch(t *testing.T) {
	body := encodeGBK(t, strings.Join([]string{
		quoteLine("sh000001", "上证指数", "-0.82"),
		quoteLine("hk00700", "腾讯控股", "-2.58"),
		quoteLine("usAAPL", "苹果", "1.52"),
	}, "\n"))

	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if !strings.HasPrefix(r.URL.Path, "/q=") {
			t.Errorf("unexpected path %q", r.URL.Path)
		}
		w.Write(body)
	}))
	defer server.Close()

	provider := NewTencent(server.Client().Timeout)
	provider.Endpoint = server.URL + "/q="
	provider.Client = server.Client()

	codes := []string{"sh000001", "hk00700", "usAAPL", "sz000001"}
	got, missing, err := provider.Fetch(context.Background(), codes)
	if err != nil {
		t.Fatalf("Fetch: %v", err)
	}
	if len(got) != 3 {
		t.Fatalf("expected 3 quotes, got %d: %+v", len(got), got)
	}
	if q := got["sh000001"]; q.Name != "上证指数" || q.ChangePct != -0.82 || q.Code != "sh000001" {
		t.Fatalf("unexpected first quote: %+v", q)
	}
	if q := got["usAAPL"]; q.Name != "苹果" || q.ChangePct != 1.52 || q.Code != "usAAPL" {
		t.Fatalf("unexpected US quote: %+v", q)
	}
	if len(missing) != 1 || missing[0] != "sz000001" {
		t.Fatalf("expected sz000001 missing, got %v", missing)
	}
}

func TestTencentFetchOneNotFound(t *testing.T) {
	body := encodeGBK(t, quoteLine("sh000001", "上证指数", "1.0"))
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Write(body)
	}))
	defer server.Close()

	provider := NewTencent(server.Client().Timeout)
	provider.Endpoint = server.URL + "/q="
	provider.Client = server.Client()

	if _, err := provider.FetchOne(context.Background(), "sz000001"); !errors.Is(err, ErrNotFound) {
		t.Fatalf("expected ErrNotFound, got %v", err)
	}
	got, err := provider.FetchOne(context.Background(), "sh000001")
	if err != nil || got.Name != "上证指数" {
		t.Fatalf("unexpected quote: %+v, err=%v", got, err)
	}
}

func TestTencentFetchUpstreamError(t *testing.T) {
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(http.StatusInternalServerError)
	}))
	defer server.Close()

	provider := NewTencent(server.Client().Timeout)
	provider.Endpoint = server.URL + "/q="
	provider.Client = server.Client()

	if _, err := provider.FetchOne(context.Background(), "sh000001"); !errors.Is(err, ErrUpstream) {
		t.Fatalf("expected ErrUpstream, got %v", err)
	}
}

func TestParseTencentSkipsInvalidEntries(t *testing.T) {
	text := strings.Join([]string{
		quoteLine("sh000001", "", "1.0"),     // 名称为空
		quoteLine("sz000001", "坏的条目", "abc"), // 涨跌幅非数字
		"v_pv_none_match=\"1\";",
	}, "\n")

	rows, err := parseTencent([]byte(text))
	if err != nil {
		t.Fatalf("parse: %v", err)
	}
	if _, ok := quoteFromFields(rows["sh000001"]); ok {
		t.Fatal("empty name must be rejected")
	}
	if _, ok := quoteFromFields(rows["sz000001"]); ok {
		t.Fatal("invalid change_pct must be rejected")
	}
}

func TestParseTencentRejectsEmptyBody(t *testing.T) {
	if _, err := parseTencent([]byte("not a quote response")); !errors.Is(err, errNoQuotes) {
		t.Fatalf("expected errNoQuotes, got %v", err)
	}
}
