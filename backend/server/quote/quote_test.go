package quote

import (
	"errors"
	"testing"
)

func TestNormalize(t *testing.T) {
	cases := []struct {
		market Market
		code   string
		want   string
	}{
		{MarketSH, "600519", "sh600519"},
		{MarketSH, "sh600519", "sh600519"},
		{MarketSZ, "000001", "sz000001"},
		{MarketBJ, "830799", "bj830799"},
		{MarketHK, "700", "hk00700"},
		{MarketHK, "00700", "hk00700"},
		{MarketUS, "aapl", "usAAPL"},
		{MarketUS, "usbrk.b", "usBRK.B"},
		{MarketUS, "BRK-B", "usBRK-B"},
	}
	for _, c := range cases {
		got, err := Normalize(c.market, c.code)
		if err != nil {
			t.Fatalf("Normalize(%s, %q): %v", c.market, c.code, err)
		}
		if got != c.want {
			t.Fatalf("Normalize(%s, %q) = %q, want %q", c.market, c.code, got, c.want)
		}
	}
}

func TestNormalizeRejectsInvalid(t *testing.T) {
	cases := []struct {
		market Market
		code   string
	}{
		{MarketSH, ""},
		{MarketSH, "12345"},
		{MarketSZ, "1234567"},
		{MarketBJ, "abcdef"},
		{MarketHK, "123456"},
		{MarketUS, "123"},
		{MarketUS, "-AAPL"},
		{Market("zz"), "600519"},
	}
	for _, c := range cases {
		if _, err := Normalize(c.market, c.code); !errors.Is(err, ErrInvalidCode) {
			t.Fatalf("Normalize(%s, %q) error = %v, want ErrInvalidCode", c.market, c.code, err)
		}
	}
}

func TestParseMarket(t *testing.T) {
	for _, raw := range []string{"SH", " sh ", "sz", "bj", "hk", "us"} {
		if _, err := ParseMarket(raw); err != nil {
			t.Fatalf("ParseMarket(%q): %v", raw, err)
		}
	}
	if _, err := ParseMarket("nasdaq"); !errors.Is(err, ErrInvalidCode) {
		t.Fatalf("expected ErrInvalidCode for unknown market, got %v", err)
	}
}
