// The classic first program.
import sys

fn main() {
    let name: String = "Farx"
    let version: Float = 1.0

    print("Welcome to " + name)
    print("version {version}")

    if version >= 1.0 {
        print("Language is ready! Running on {sys.platform()}.")
    }
}
