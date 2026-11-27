import collections
fn main() {
    let nums = [1, 2, 3]
    print(collections.map(nums, x => x * 10).join(","))
    print(str(collections.filter(nums, x => x > 1)))
}
