//go:build !vein

package main

import "github.com/gin-gonic/gin"

func veinCommand() bool            { return false }
func startVein(*gin.Engine) func() { return func() {} }
