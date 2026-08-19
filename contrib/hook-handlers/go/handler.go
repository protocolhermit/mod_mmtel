// HTTP handler and entrypoint for the Go reference hook handler.
package main

import (
	"encoding/json"
	"fmt"
	"log"
	"net/http"
	"os"
)

const defaultAddr = ":8090"

// BuildPlan evaluates all three reference use cases against req and returns
// the resulting ActionPlan. Actions is always a non-nil, possibly-empty
// slice: json.Marshal of a nil slice produces "actions":null, which fails
// mm_hook_json_parse_plan's cJSON_Array check on the C side (design spec
// 4.2 rule 5 requires "actions" to be an array, even an empty one).
func BuildPlan(req HookRequest) ActionPlan {
	actions := []Action{}
	if req.UserData == nil || req.UserData.RawXML == "" {
		return ActionPlan{Actions: actions}
	}

	root, err := ParseEnvelope(req.UserData.RawXML)
	if err != nil {
		log.Printf("mmtel-hook: malformed raw_xml, returning empty plan: %v", err)
		return ActionPlan{Actions: actions}
	}
	services := root.Find(nsXCAP, "MMTelServices")
	if services == nil {
		return ActionPlan{Actions: actions}
	}

	actions = append(actions, BuildOIRActions(services, req.CallContext)...)
	actions = append(actions, BuildBillingActions(services)...)
	actions = append(actions, BuildRingingActions(services, req.CallContext)...)
	return ActionPlan{Actions: actions}
}

func handle(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	var req HookRequest
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		http.Error(w, "malformed request body", http.StatusBadRequest)
		return
	}

	// Handlers must reject unknown hook_version rather than guess (spec 4.1).
	if req.HookVersion != HookVersion {
		http.Error(w, fmt.Sprintf("unsupported hook_version %d", req.HookVersion),
			http.StatusBadRequest)
		return
	}

	plan := BuildPlan(req)
	w.Header().Set("Content-Type", "application/json")
	if err := json.NewEncoder(w).Encode(plan); err != nil {
		log.Printf("mmtel-hook: encode response: %v", err)
	}
}

func main() {
	addr := defaultAddr
	if len(os.Args) > 1 {
		addr = ":" + os.Args[1]
	}
	http.HandleFunc("/hook", handle)
	log.Printf("mmtel hook reference handler (go) listening on %s/hook", addr)
	log.Fatal(http.ListenAndServe(addr, nil))
}
