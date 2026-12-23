package models

import (
	"encoding/json"
	"fmt"
	"strconv"
	"strings"
)

// DeviceConfigPayload 是设备配置整包的唯一结构：App 提交、服务端存储、
// 设备拉取三方共用。任何一项变更都生成新版本整包，不做增量补丁。
type DeviceConfigPayload struct {
	Display DeviceDisplayConfig `json:"display"`
	Focus   DeviceFocusConfig   `json:"focus"`
	Market  DeviceMarketConfig  `json:"market"`
}

type DeviceDisplayConfig struct {
	Flip            bool          `json:"flip"`              // 翻转显示
	NextIntervalSec int           `json:"next_interval_sec"` // 轮播间隔 5~120 秒
	NightOff        NightOffWindow `json:"night_off"`        // 夜间熄屏时段
}

type NightOffWindow struct {
	Enabled bool   `json:"enabled"`
	Start   string `json:"start"` // "HH:MM"
	End     string `json:"end"`   // "HH:MM"
}

type DeviceFocusConfig struct {
	Enabled     bool `json:"enabled"`
	SitMinutes  int  `json:"sit_minutes"`  // 久坐阈值 5~180 分钟
	RestMinutes int  `json:"rest_minutes"` // 休息阈值 1~60 分钟
	DailyGoal   int  `json:"daily_goal"`   // 每日循环目标 1~20
}

type DeviceMarketConfig struct {
	Enabled bool `json:"enabled"` // 行情 banner 开关
	RedUp   bool `json:"red_up"`  // true=红涨绿跌，false=绿涨红跌
}

// DefaultDeviceConfigPayload 是设备绑定后未收到任何 App 修改前的整包默认值，
// 与固件内置兜底默认值保持一致（focus 45/5/6、轮播 30s、夜间熄屏关闭、行情开）。
func DefaultDeviceConfigPayload() DeviceConfigPayload {
	return DeviceConfigPayload{
		Display: DeviceDisplayConfig{
			Flip: false, NextIntervalSec: 30,
			NightOff: NightOffWindow{Enabled: false, Start: "23:00", End: "07:00"},
		},
		Focus:   DeviceFocusConfig{Enabled: true, SitMinutes: 45, RestMinutes: 5, DailyGoal: 6},
		Market:  DeviceMarketConfig{Enabled: true, RedUp: true},
	}
}

func parseHHMM(text string) bool {
	parts := strings.Split(text, ":")
	if len(parts) != 2 {
		return false
	}
	hour, err := strconv.Atoi(parts[0])
	if err != nil || hour < 0 || hour > 23 {
		return false
	}
	minute, err := strconv.Atoi(parts[1])
	if err != nil || minute < 0 || minute > 59 {
		return false
	}
	return true
}

func (c *DeviceDisplayConfig) Validate() error {
	if c.NextIntervalSec < 5 || c.NextIntervalSec > 120 {
		return fmt.Errorf("轮播间隔必须在 5~120 秒")
	}
	if !parseHHMM(c.NightOff.Start) || !parseHHMM(c.NightOff.End) {
		return fmt.Errorf("夜间熄屏时段必须是 HH:MM 格式")
	}
	if c.NightOff.Enabled && c.NightOff.Start == c.NightOff.End {
		return fmt.Errorf("夜间熄屏起止时间不能相同")
	}
	return nil
}

func (c *DeviceFocusConfig) Validate() error {
	if c.SitMinutes < 5 || c.SitMinutes > 180 {
		return fmt.Errorf("久坐阈值必须在 5~180 分钟")
	}
	if c.RestMinutes < 1 || c.RestMinutes > 60 {
		return fmt.Errorf("休息阈值必须在 1~60 分钟")
	}
	if c.DailyGoal < 1 || c.DailyGoal > 20 {
		return fmt.Errorf("每日循环目标必须在 1~20")
	}
	return nil
}

// SectionNames 是允许整段提交的配置组名；未知组名直接拒绝。
var deviceConfigSectionNames = []string{"display", "focus", "market"}

// MergeSections 把提交的整段配置合并到当前整包上并返回新整包。
// 每段必须完整提交（段内全量字段），不做字段级补丁。
func MergeSections(current DeviceConfigPayload, body []byte) (DeviceConfigPayload, error) {
	var raw map[string]json.RawMessage
	if err := json.Unmarshal(body, &raw); err != nil {
		return current, fmt.Errorf("请求体不是合法 JSON")
	}
	next := current
	for _, name := range deviceConfigSectionNames {
		section, ok := raw[name]
		if !ok {
			continue
		}
		switch name {
		case "display":
			var patch DeviceDisplayConfig
			if err := json.Unmarshal(section, &patch); err != nil {
				return current, fmt.Errorf("display 配置不合法")
			}
			if err := patch.Validate(); err != nil {
				return current, err
			}
			next.Display = patch
		case "focus":
			var patch DeviceFocusConfig
			if err := json.Unmarshal(section, &patch); err != nil {
				return current, fmt.Errorf("focus 配置不合法")
			}
			if err := patch.Validate(); err != nil {
				return current, err
			}
			next.Focus = patch
		case "market":
			var patch DeviceMarketConfig
			if err := json.Unmarshal(section, &patch); err != nil {
				return current, fmt.Errorf("market 配置不合法")
			}
			next.Market = patch
		}
		delete(raw, name)
	}
	if len(raw) > 0 {
		return current, fmt.Errorf("配置只包含 display/focus/market 三组")
	}
	return next, nil
}
