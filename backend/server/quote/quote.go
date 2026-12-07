package quote

// 行情领域的最小模型与股票代号规范化。
//
// 本包只关心“怎样得到一个合法代号”和“外部数据源返回什么”，
// 不依赖数据库、配置或 HTTP 路由；租户关注列表和刷新调度由上层负责。

import (
	"context"
	"errors"
	"fmt"
	"regexp"
	"strings"
)

var (
	// ErrInvalidCode 表示用户输入的市场/代码格式不合法。
	ErrInvalidCode = errors.New("股票代号不合法")
	// ErrNotFound 表示数据源没有返回该代号的行情。
	ErrNotFound = errors.New("未找到该股票的行情")
	// ErrUpstream 表示数据源网络、HTTP 或解码失败。
	ErrUpstream = errors.New("行情源请求失败")
)

// Quote 是设备与用户页面展示所需的最小行情快照。
type Quote struct {
	Code      string  `json:"code"`
	Name      string  `json:"name"`
	ChangePct float64 `json:"change_pct"`
}

// Market 是用户可选的行情市场，与腾讯行情代号前缀一致。
type Market string

const (
	MarketSH Market = "sh"
	MarketSZ Market = "sz"
	MarketBJ Market = "bj"
	MarketHK Market = "hk"
	MarketUS Market = "us"
)

var (
	digits6 = regexp.MustCompile(`^[0-9]{6}$`)
	digits5 = regexp.MustCompile(`^[0-9]{1,5}$`)
	usCode  = regexp.MustCompile(`^[A-Z][A-Z0-9.-]{0,9}$`)
)

// Provider 抽象外部行情数据源，便于测试和服务层解耦。
type Provider interface {
	Fetch(ctx context.Context, codes []string) (map[string]Quote, []string, error)
	FetchOne(ctx context.Context, code string) (Quote, error)
}

// ParseMarket 校验并规范化市场标识。
func ParseMarket(raw string) (Market, error) {
	market := Market(strings.ToLower(strings.TrimSpace(raw)))
	switch market {
	case MarketSH, MarketSZ, MarketBJ, MarketHK, MarketUS:
		return market, nil
	default:
		return "", fmt.Errorf("%w: 未知市场 %q", ErrInvalidCode, raw)
	}
}

// Normalize 把市场 + 裸代码组合成数据源代号。
//
// 用户页面提交的是“市场下拉 + 裸代码”，例如 sh + 600519、hk + 700、
// us + aapl；也容忍调用方直接传入带前缀的代号。
func Normalize(market Market, raw string) (string, error) {
	m, err := ParseMarket(string(market))
	if err != nil {
		return "", err
	}

	code := strings.TrimSpace(raw)
	if code == "" {
		return "", fmt.Errorf("%w: 代码不能为空", ErrInvalidCode)
	}
	// 容忍 sh600519 / usAAPL 这类已带前缀的输入。
	if len(code) > len(m) && strings.EqualFold(code[:len(m)], string(m)) {
		code = code[len(m):]
	}
	code = strings.ToUpper(code)

	switch m {
	case MarketSH, MarketSZ, MarketBJ:
		if !digits6.MatchString(code) {
			return "", fmt.Errorf("%w: 沪深北股票代码需要 6 位数字", ErrInvalidCode)
		}
		return string(m) + code, nil
	case MarketHK:
		if !digits5.MatchString(code) {
			return "", fmt.Errorf("%w: 港股代码需要 1~5 位数字", ErrInvalidCode)
		}
		for len(code) < 5 {
			code = "0" + code
		}
		return string(m) + code, nil
	case MarketUS:
		if !usCode.MatchString(code) {
			return "", fmt.Errorf("%w: 美股代码需以字母开头，可含数字、点和连字符", ErrInvalidCode)
		}
		return string(m) + code, nil
	}
	return "", ErrInvalidCode
}
