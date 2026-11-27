// Classes, inheritance and polymorphism.
class Shape {
    let name: String
    fn init(name: String) {
        self.name = name
    }
    fn area() -> Float {
        return 0.0
    }
    fn describe() -> String {
        return "{self.name} with area {self.area()}"
    }
}

class Circle extends Shape {
    let radius: Float
    fn init(radius: Float) {
        super.init("Circle")
        self.radius = radius
    }
    fn area() -> Float {
        return 3.14159 * self.radius * self.radius
    }
}

class Rect extends Shape {
    let w: Float
    let h: Float
    fn init(w: Float, h: Float) {
        super.init("Rect")
        self.w = w
        self.h = h
    }
    fn area() -> Float {
        return self.w * self.h
    }
}

fn main() {
    let shapes: Array<Shape> = [new Circle(2.0), new Rect(3.0, 4.0)]
    for s in shapes {
        print(s.describe())
    }
}
