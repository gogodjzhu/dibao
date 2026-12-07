package quote

// 腾讯行情（qt.gtimg.cn）抓取与解析。
//
// 请求：GET https://qt.gtimg.cn/q=sh000001,sz399001,usAAPL
// 响应为 GBK 编码的多行文本，每行形如：
//
//	v_sh000001="1~上证指数~000001~3651.43~3681.47~...~-30.04~-0.82~...";
//
// 用 "~" 分割后，三个市场实测字段位置一致：
//   [1] 名称、[3] 现价、[4] 昨收、[32] 涨跌幅（百分比）。
//
// 无效编号不会出现在响应里；单行字段残缺或涨跌幅非法时跳过该条。

import (
	"context"
	"errors"
	"fmt"
	"io"
	"math"
	"net/http"
	"strconv"
	"strings"
	"time"

	"golang.org/x/text/encoding/simplifiedchinese"
)

const (
	DefaultEndpoint = "https://qt.gtimg.cn/q="
	maxBodyBytes    = 1 << 20
	batchSize       = 50
	// changePctField 为 "~" 分割后的涨跌幅下标
	changePctField = 32
)

var errNoQuotes = errors.New("no valid quotes in response")

// Tencent 是腾讯公开行情接口的实现。
type Tencent struct {
	Endpoint string
	Client   *http.Client
}

func NewTencent(timeout time.Duration) *Tencent {
	return &Tencent{
		Endpoint: DefaultEndpoint,
		Client:   &http.Client{Timeout: timeout},
	}
}

// Fetch 批量拉取代号行情，返回按代号索引的结果与缺失列表。
// 单批无有效行情不视为失败，只把代号计入 missing；网络/HTTP/解码错误才会返回 error。
func (t *Tencent) Fetch(ctx context.Context, codes []string) (map[string]Quote, []string, error) {
	if len(codes) == 0 {
		return map[string]Quote{}, nil, nil
	}

	out := make(map[string]Quote, len(codes))
	var missing []string
	for start := 0; start < len(codes); start += batchSize {
		end := start + batchSize
		if end > len(codes) {
			end = len(codes)
		}
		rows, err := t.fetchBatch(ctx, codes[start:end])
		if err != nil {
			return nil, nil, err
		}
		for _, code := range codes[start:end] {
			fields, ok := rows[strings.ToLower(code)]
			if !ok {
				missing = append(missing, code)
				continue
			}
			item, ok := quoteFromFields(fields)
			if !ok {
				missing = append(missing, code)
				continue
			}
			item.Code = code
			out[code] = item
		}
	}
	return out, missing, nil
}

// FetchOne 用于用户添加关注时的实时校验；数据源没有该代号时返回 ErrNotFound。
func (t *Tencent) FetchOne(ctx context.Context, code string) (Quote, error) {
	got, _, err := t.Fetch(ctx, []string{code})
	if err != nil {
		return Quote{}, err
	}
	item, ok := got[code]
	if !ok {
		return Quote{}, fmt.Errorf("%w: %s", ErrNotFound, code)
	}
	return item, nil
}

func (t *Tencent) fetchBatch(ctx context.Context, codes []string) (map[string][]string, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, t.Endpoint+strings.Join(codes, ","), nil)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrUpstream, err)
	}
	// 部分 CDN 会拒绝空 User-Agent，带上便于排查的来源标识
	req.Header.Set("User-Agent", "dibao/1.0")

	resp, err := t.Client.Do(req)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrUpstream, err)
	}
	defer resp.Body.Close()

	if resp.StatusCode != http.StatusOK {
		return nil, fmt.Errorf("%w: unexpected status %s", ErrUpstream, resp.Status)
	}

	raw, err := io.ReadAll(io.LimitReader(resp.Body, maxBodyBytes))
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrUpstream, err)
	}

	// 行情接口固定返回 GBK，显式转成 UTF-8 后再按字符串解析
	text, err := simplifiedchinese.GBK.NewDecoder().Bytes(raw)
	if err != nil {
		return nil, fmt.Errorf("%w: decode gbk: %v", ErrUpstream, err)
	}

	rows, err := parseTencent(text)
	if errors.Is(err, errNoQuotes) {
		return map[string][]string{}, nil
	}
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrUpstream, err)
	}
	return rows, nil
}

// parseTencent 把原始响应转换成按小写代号索引的字段数组。
func parseTencent(text []byte) (map[string][]string, error) {
	rows := make(map[string][]string)
	for _, line := range strings.Split(string(text), "\n") {
		line = strings.TrimSpace(line)
		if !strings.HasPrefix(line, "v_") {
			continue
		}
		eq := strings.IndexByte(line, '=')
		if eq < 0 {
			continue
		}

		key := strings.TrimSpace(line[2:eq])
		body := strings.TrimSpace(line[eq+1:])
		body = strings.TrimSuffix(body, ";")
		body = strings.Trim(body, "\"")
		if key == "" || body == "" {
			continue
		}
		// 数据源通常保留美股大小写，这里统一小写匹配以兼容不同写法
		rows[strings.ToLower(key)] = strings.Split(body, "~")
	}

	if len(rows) == 0 {
		return nil, errNoQuotes
	}
	return rows, nil
}

func quoteFromFields(fields []string) (Quote, bool) {
	if len(fields) <= changePctField {
		return Quote{}, false
	}

	name := strings.TrimSpace(fields[1])
	if name == "" {
		return Quote{}, false
	}

	pct, err := strconv.ParseFloat(strings.TrimSpace(fields[changePctField]), 64)
	if err != nil || math.IsNaN(pct) || math.IsInf(pct, 0) {
		return Quote{}, false
	}

	return Quote{Name: name, ChangePct: pct}, true
}
