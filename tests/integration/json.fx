import json
fn main() {
    let data = ["name": "Ada", "langs": ["C", "Farx"]]
    print(json.encode(data))
    let parsed = json.decode("\{\"name\":\"Ada\",\"year\":1815\}")
    print(parsed["name"])
}
