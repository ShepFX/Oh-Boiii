package main

import (
	"net/netip"
	"time"
)

// maxTrackedAddresses bounds the memory a flood from forged addresses can use.
const maxTrackedAddresses = 100_000

type bucket struct {
	tokens  float64
	updated time.Time
}

// limiter allows each IP address a steady rate of packets with short bursts.
type limiter struct {
	perSecond float64
	burst     float64
	buckets   map[netip.Addr]bucket
}

func newLimiter(perSecond, burst float64) *limiter {
	return &limiter{perSecond: perSecond, burst: burst, buckets: map[netip.Addr]bucket{}}
}

func (l *limiter) refilled(b bucket, now time.Time) float64 {
	return min(l.burst, b.tokens+now.Sub(b.updated).Seconds()*l.perSecond)
}

func (l *limiter) allow(ip netip.Addr, now time.Time) bool {
	b, known := l.buckets[ip]
	if !known {
		if len(l.buckets) >= maxTrackedAddresses {
			clear(l.buckets)
		}
		b = bucket{tokens: l.burst, updated: now}
	}
	tokens := l.refilled(b, now)
	allowed := tokens >= 1
	if allowed {
		tokens--
	}
	l.buckets[ip] = bucket{tokens: tokens, updated: now}
	return allowed
}

// expire forgets addresses that are back to a full allowance.
func (l *limiter) expire(now time.Time) {
	for ip, b := range l.buckets {
		if l.refilled(b, now) >= l.burst {
			delete(l.buckets, ip)
		}
	}
}
