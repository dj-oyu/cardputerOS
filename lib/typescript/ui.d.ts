/** Cardputer UI contract shared by the TSX compiler and editor. */
declare namespace UI {
    namespace JSX {
        interface Element { readonly __widget: unique symbol }
        interface ElementChildrenAttribute { children: {} }
        interface IntrinsicElements {}
    }
    type Child = JSX.Element | string | number | boolean | null | undefined | readonly Child[];
    interface StackProps { gap?: number; padding?: number; children?: Child }
    interface TextProps { size?: number; color?: number; children?: string | number | readonly (string | number)[] }
    interface ButtonProps { onPress: () => void; disabled?: boolean; children: string }
    function createElement(component: Function, props: unknown, ...children: Child[]): JSX.Element;
    function Fragment(props: { children?: Child }): JSX.Element;
}

declare function Column(props: UI.StackProps): UI.JSX.Element;
declare function Row(props: UI.StackProps): UI.JSX.Element;
declare function Text(props: UI.TextProps): UI.JSX.Element;
declare function Button(props: UI.ButtonProps): UI.JSX.Element;
declare function redraw(): void;
