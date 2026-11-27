class Animal {
    let name: String
    let sound: String
    fn init(name: String, sound: String) {
        self.name = name
        self.sound = sound
    }
    fn speak() -> String {
        return self.sound + "! I am " + self.name
    }
}
class Dog extends Animal {
    fn fetch(item: String) -> String {
        return self.name + " fetches the " + item
    }
}
fn main() {
    print(new Animal("Cat", "Meow").speak())
    let d = new Dog("Rex", "Woof")
    print(d.speak())
    print(d.fetch("ball"))
}
