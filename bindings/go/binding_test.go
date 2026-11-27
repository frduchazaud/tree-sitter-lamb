package tree_sitter_lamb_test

import (
	"testing"

	tree_sitter "github.com/smacker/go-tree-sitter"
	"github.com/tree-sitter/tree-sitter-lamb"
)

func TestCanLoadGrammar(t *testing.T) {
	language := tree_sitter.NewLanguage(tree_sitter_lamb.Language())
	if language == nil {
		t.Errorf("Error loading Lamb grammar")
	}
}
